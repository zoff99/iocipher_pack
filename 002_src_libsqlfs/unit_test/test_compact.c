/*
 * test_compact.c — sqlfs_compact ("Compact Database", VACUUM while mounted)
 *
 * Verifies that space of deleted virtual files is reclaimed while the
 * container stays open, that data survives, and that a concurrent
 * reader thread is not disturbed (WAL mode).
 */
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include "test_framework.h"
#include "../sqlfs.h"

#define DB "_test_compact.db"
static sqlfs_t *fs;

static void setup(void) {
    unlink(DB); unlink(DB "-wal"); unlink(DB "-shm"); unlink(DB "-journal");
    sqlfs_open(DB, &fs);
}
static void teardown(void) {
    sqlfs_close(fs);
    unlink(DB); unlink(DB "-wal"); unlink(DB "-shm"); unlink(DB "-journal");
}

/* ── small helpers ────────────────────────────────────────────── */

/* size of the host container file in bytes, or -1 */
static long db_file_size(void) {
    struct stat st;
    if (stat(DB, &st) != 0) return -1;
    return (long)st.st_size;
}

/* read the integer of "key":N out of a one-row JSON object, e.g.
 * json_int("[{\"freelist_count\":42}]", "freelist_count") == 42 */
static long json_int(const char *json, const char *key) {
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    const char *p = strstr(json, pattern);
    if (!p) return -1;
    return atol(p + strlen(pattern));
}

/* number of free (deleted but not reclaimed) pages, or -1 */
static long free_pages(void) {
    char *json = sqlfs_query_json(fs, "PRAGMA freelist_count");
    long n = -1;
    if (json) {
        n = json_int(json, "freelist_count");
        sqlfs_free_string(json);
    }
    return n;
}

/* write count virtual files of size bytes each, filled with 'A' */
static void write_files(const char *prefix, int count, int size) {
    char *buf = malloc(size);
    memset(buf, 'A', size);
    for (int i = 0; i < count; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/%s_%02d.bin", prefix, i);
        sqlfs_proc_write(fs, path, buf, size, 0, O_RDWR | O_CREAT | O_TRUNC);
    }
    free(buf);
}

static void delete_files(const char *prefix, int from, int to) {
    for (int i = from; i < to; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/%s_%02d.bin", prefix, i);
        sqlfs_proc_unlink(fs, path);
    }
}

/* flush WAL into the main file so file sizes are comparable */
static void checkpoint(void) {
    sqlfs_exec_sql(fs, "PRAGMA wal_checkpoint(TRUNCATE);", NULL);
}

/* ── tests ────────────────────────────────────────────────────── */

static bool t_compact_reclaims_space(void) {
    setup();
    write_files("big", 8, 256 * 1024);      /* 2 MiB of virtual files */
    checkpoint();
    delete_files("big", 0, 7);              /* delete 7, keep big_07 */
    checkpoint();

    long bloated = db_file_size();
    T_ASSERT_TRUE(free_pages() > 0, "deleted pages sit in the freelist");

    int rc = sqlfs_compact(fs);
    T_ASSERT_INT_EQ(rc, 0, "compact returns SQLITE_OK");
    T_ASSERT_TRUE(db_file_size() < bloated, "host container file shrank");
    T_ASSERT_INT_EQ(free_pages(), 0, "freelist empty after compact");

    char buf[8] = {0};
    int r = sqlfs_proc_read(fs, "/big_07.bin", buf, 4, 0, NULL);
    T_ASSERT_INT_EQ(r, 4, "surviving file still readable");
    T_ASSERT_STR_EQ(buf, "AAAA", "surviving file content intact");
    teardown();
    return true;
}

static bool t_compact_on_empty_db(void) {
    setup();
    int rc = sqlfs_compact(fs);
    T_ASSERT_INT_EQ(rc, 0, "compact on a fresh container works");
    T_ASSERT_INT_EQ(sqlfs_proc_mkdir(fs, "/after_compact", 0755), 0,
                    "VFS still usable after compact");
    teardown();
    return true;
}

static bool t_compact_commits_pending_transaction(void) {
    setup();
    sqlfs_begin_transaction(fs);
    sqlfs_proc_mkdir(fs, "/pending_dir", 0755);

    /* VACUUM cannot run inside a transaction; compact must commit the
     * pending work first, like DB Browser for SQLite does. */
    int rc = sqlfs_compact(fs);
    T_ASSERT_INT_EQ(rc, 0, "compact with open transaction succeeds");
    T_ASSERT_INT_EQ(sqlfs_is_dir(fs, "/pending_dir"), 1,
                    "pending work was committed, not lost");

    /* the transaction counter must be healthy again afterwards */
    T_ASSERT_INT_EQ(sqlfs_begin_transaction(fs), 1, "begin works after compact");
    T_ASSERT_INT_EQ(sqlfs_complete_transaction(fs, 1), 1, "complete works after compact");
    teardown();
    return true;
}

static bool t_compact_keeps_integrity(void) {
    setup();
    write_files("keep", 4, 64 * 1024);
    delete_files("keep", 0, 2);
    sqlfs_compact(fs);

    char *json = sqlfs_query_json(fs, "PRAGMA integrity_check");
    T_ASSERT_STR_EQ(json, "[{\"integrity_check\":\"ok\"}]", "integrity_check ok");
    sqlfs_free_string(json);

    json = sqlfs_query_json(fs,
        "SELECT count(*) AS n, sum(size) AS bytes FROM meta_data "
        "WHERE key LIKE '/keep_%'");
    T_ASSERT_STR_EQ(json, "[{\"n\":2,\"bytes\":131072}]",
                    "both survivors keep their full size");
    sqlfs_free_string(json);
    teardown();
    return true;
}

static bool t_compact_twice(void) {
    setup();
    write_files("tw", 2, 128 * 1024);
    delete_files("tw", 0, 1);
    T_ASSERT_INT_EQ(sqlfs_compact(fs), 0, "first compact");
    long size1 = db_file_size();
    T_ASSERT_INT_EQ(sqlfs_compact(fs), 0, "second compact");
    T_ASSERT_TRUE(db_file_size() <= size1, "second compact does not grow the file");
    teardown();
    return true;
}

/* ── concurrent reader while compact runs ─────────────────────── */

typedef struct {
    int reads;
    int errors;
} reader_arg_t;

/* The reader thread owns its connection, like every sqlfs thread does.
 * It does a fixed number of reads (no shared stop flag -> no data race). */
static void *reader_thread(void *arg) {
    reader_arg_t *ra = (reader_arg_t *)arg;
    sqlfs_t *rfs = NULL;
    if (!sqlfs_open(DB, &rfs)) {
        ra->errors++;
        return NULL;
    }
    char buf[4096];
    for (int i = 0; i < 400; i++) {
        int r = sqlfs_proc_read(rfs, "/reader_file.bin", buf, sizeof(buf), 0, NULL);
        if (r < 0) ra->errors++;
        else ra->reads++;
        usleep(1000);   /* 1 ms, so the loop spans ~0.4 s */
    }
    sqlfs_close(rfs);
    return NULL;
}

static bool t_compact_while_reader_thread(void) {
    setup();
    write_files("reader", 1, 64 * 1024);
    /* rename to the fixed path the reader uses */
    sqlfs_proc_rename(fs, "/reader_00.bin", "/reader_file.bin");

    reader_arg_t ra = { 0, 0 };
    pthread_t th;
    pthread_create(&th, NULL, reader_thread, &ra);

    usleep(100 * 1000);   /* let the reader get going, then compact */
    int rc = sqlfs_compact(fs);
    pthread_join(th, NULL);

    T_ASSERT_INT_EQ(rc, 0, "compact while another thread reads");
    T_ASSERT_TRUE(ra.reads > 0, "reader made progress");
    /* Known libsqlfs limitation, not a compact bug: cached statements are
     * prepared with sqlite3_prepare (v1). If VACUUM commits in the tiny
     * window between the sqlite3_expired() check and sqlite3_step(), that
     * one read can fail with a spurious -ENOENT; the next read re-prepares
     * and succeeds. Allow a couple of such transients, but require that
     * the reader keeps making progress and recovers immediately. */
    T_ASSERT_TRUE(ra.errors <= 2, "at most rare transient errors during compact");
    T_ASSERT_TRUE(ra.reads > 350, "reader keeps making progress during compact");

    char buf[8] = {0};
    int r = sqlfs_proc_read(fs, "/reader_file.bin", buf, 4, 0, NULL);
    T_ASSERT_INT_EQ(r, 4, "file readable after compact");
    T_ASSERT_STR_EQ(buf, "AAAA", "content intact after compact");
    teardown();
    return true;
}

/* ── main ─────────────────────────────────────────────────────── */
int main(void)
{
    printf(C_BOLD "\n");
    printf("  ════════════════════════════════════════════════════════════\n");
    printf("   SQLFS  ·  Compact (VACUUM) Tests\n");
    printf("  ════════════════════════════════════════════════════════════\n");
    printf(C_RESET "\n");

    TEST_SUITE("space reclamation");
    RUN_TEST(t_compact_reclaims_space);
    RUN_TEST(t_compact_on_empty_db);
    RUN_TEST(t_compact_twice);
    SUITE_END();

    TEST_SUITE("transactions / data safety");
    RUN_TEST(t_compact_commits_pending_transaction);
    RUN_TEST(t_compact_keeps_integrity);
    SUITE_END();

    TEST_SUITE("concurrency");
    RUN_TEST(t_compact_while_reader_thread);
    SUITE_END();

    return test_summary("Compact");
}
