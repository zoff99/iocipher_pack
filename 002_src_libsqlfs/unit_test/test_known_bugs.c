/*
 * test_known_bugs.c - every test here shows one bug in sqlfs.c.
 *
 * Each test checks the CORRECT behavior, so it fails until the bug is
 * fixed. After the fix it protects against the bug coming back.
 *
 * Some of these bugs crash or never return. So every test runs in its own
 * process with a time limit, and the other tests still run after a crash.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include "sqlite3.h"
#include "test_framework.h"
#include "../sqlfs.h"

#define DB "_test_known_bugs.db"
#define TEST_MAX_SECONDS 60
#define CREATE_FLAGS (O_RDWR | O_CREAT)

static sqlfs_t *fs;

/* ---- small helpers ---- */

static void delete_db(void)
{
    unlink(DB);
    unlink(DB "-wal");
    unlink(DB "-shm");
    unlink(DB "-journal");
}

static void setup(void)
{
    delete_db();
    if (sqlfs_open(DB, &fs) != 1)
    {
        printf("can not open the database\n");
        _exit(1);
    }
}

static void teardown(void)
{
    sqlfs_close(fs);
    delete_db();
}

static void write_text(const char *path, const char *text)
{
    sqlfs_proc_write(fs, path, text, strlen(text), 0, CREATE_FLAGS);
}

/* returns true if the file exists and has exactly this text */
static bool file_has_text(const char *path, const char *text)
{
    char buffer[64];
    memset(buffer, 0, sizeof(buffer));

    int bytes = sqlfs_proc_read(fs, path, buffer, sizeof(buffer) - 1, 0, NULL);
    if (bytes != (int)strlen(text))
    {
        return false;
    }
    return strcmp(buffer, text) == 0;
}

/* called by readdir for every entry, counts all but "." and ".." */
static int count_entry(void *buf, const char *name, const struct stat *st,
                       off_t off)
{
    int *count = (int *)buf;
    if (strcmp(name, ".") != 0 && strcmp(name, "..") != 0)
    {
        *count = *count + 1;
    }
    return 0;
}

/* run one test in a child process, a crash or a hang is a failed test */
static bool run_in_child(bool (*test)(void))
{
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0)
    {
        printf("fork failed\n");
        return false;
    }

    if (pid == 0)
    {
        alarm(TEST_MAX_SECONDS);
        bool ok = test();
        fflush(NULL);
        _exit(ok ? 0 : 1);
    }

    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFSIGNALED(status))
    {
        printf(C_RED "    FAIL  killed by signal %d (%s)\n" C_RESET,
               WTERMSIG(status), strsignal(WTERMSIG(status)));
        return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* the same as RUN_TEST(), but in a child process */
#define RUN_ISOLATED(fn) \
    do \
    { \
        _tests_run++; \
        printf("    %-52s", #fn); \
        if (run_in_child(fn)) \
        { \
            _tests_passed++; \
            printf(C_GREEN "PASS\n" C_RESET); \
        } \
        else \
        { \
            _tests_failed++; \
        } \
    } while (0)

/* ---- rename: data is lost ---- */

/* man 2 rename: if both names are the same, do nothing */
static bool t_rename_to_same_name_keeps_file(void)
{
    setup();
    write_text("/a.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_rename(fs, "/a.txt", "/a.txt"), 0, "rename");
    T_ASSERT_TRUE(file_has_text("/a.txt", "hello"), "file must still exist");
    teardown();
    return true;
}

static bool t_failed_rename_dir_keeps_target_dir(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/from", 0755);
    sqlfs_proc_mkdir(fs, "/to", 0755);
    write_text("/to/file.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_rename(fs, "/from", "/to"), -ENOTEMPTY,
                    "target directory is not empty");
    T_ASSERT_INT_EQ(sqlfs_is_dir(fs, "/to"), 1, "target must still exist");
    teardown();
    return true;
}

static bool t_failed_rename_dir_keeps_target_file(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/dir", 0755);
    write_text("/file.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_rename(fs, "/dir", "/file.txt"), -ENOTDIR,
                    "a directory can not replace a file");
    T_ASSERT_TRUE(file_has_text("/file.txt", "hello"), "file must still exist");
    teardown();
    return true;
}

static bool t_failed_rename_file_keeps_target_dir(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/dir", 0755);
    write_text("/file.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_rename(fs, "/file.txt", "/dir"), -EISDIR,
                    "a file can not replace a directory");
    T_ASSERT_INT_EQ(sqlfs_is_dir(fs, "/dir"), 1, "directory must still exist");
    teardown();
    return true;
}

/* man 2 rename allows this, but IOCipher never replaces a directory */
static bool t_rename_dir_to_empty_dir_is_refused(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/from", 0755);
    sqlfs_proc_mkdir(fs, "/to", 0755);
    write_text("/from/file.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_rename(fs, "/from", "/to"), -ENOTEMPTY, "rename");
    T_ASSERT_TRUE(file_has_text("/from/file.txt", "hello"), "file is unchanged");
    T_ASSERT_INT_EQ(sqlfs_is_dir(fs, "/to"), 1, "target must still exist");
    teardown();
    return true;
}

static bool t_rename_dir_into_itself_is_refused(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/dir", 0755);
    write_text("/dir/file.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_rename(fs, "/dir", "/dir/sub"), -EINVAL,
                    "rename into itself");
    T_ASSERT_TRUE(file_has_text("/dir/file.txt", "hello"), "file is unchanged");
    teardown();
    return true;
}

/* ---- names with * ? [ ] are used as a search pattern ---- */

static bool t_readdir_with_brackets_in_name(void)
{
    int count = 0;

    setup();
    sqlfs_proc_mkdir(fs, "/pics [2026]", 0755);
    write_text("/pics [2026]/file.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_readdir(fs, "/pics [2026]", &count,
                                       count_entry, 0, NULL), 0, "readdir");
    T_ASSERT_INT_EQ(count, 1, "the file must be listed");
    teardown();
    return true;
}

static bool t_rmdir_with_brackets_in_name(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/pics [2026]", 0755);
    write_text("/pics [2026]/file.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_rmdir(fs, "/pics [2026]"), -ENOTEMPTY,
                    "directory is not empty");
    teardown();
    return true;
}

static bool t_rename_dir_with_brackets_in_name(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/pics [2026]", 0755);
    write_text("/pics [2026]/file.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_rename(fs, "/pics [2026]", "/new"), 0, "rename");
    T_ASSERT_TRUE(file_has_text("/new/file.txt", "hello"), "file was moved");
    teardown();
    return true;
}

static bool t_rename_dir_with_star_in_name(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/a*", 0755);
    sqlfs_proc_mkdir(fs, "/abc", 0755);
    write_text("/abc/file.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_rename(fs, "/a*", "/new"), 0, "rename");
    T_ASSERT_TRUE(file_has_text("/abc/file.txt", "hello"),
                  "file in the other directory is unchanged");
    teardown();
    return true;
}

static bool t_del_tree_with_star_in_name(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/a*", 0755);
    sqlfs_proc_mkdir(fs, "/abc", 0755);
    write_text("/abc/file.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_del_tree(fs, "/a*"), 0, "delete directory");
    T_ASSERT_TRUE(file_has_text("/abc/file.txt", "hello"),
                  "file in the other directory is unchanged");
    teardown();
    return true;
}

/* ---- memory errors ---- */

/* the buffer of the caller must not be freed */
static bool t_append_with_offset_behind_the_end(void)
{
    char data[] = "world";

    setup();
    write_text("/a.txt", "hello");
    int written = sqlfs_proc_write(fs, "/a.txt", data, 5, 1000,
                                   O_RDWR | O_APPEND);
    T_ASSERT_INT_EQ(written, 5, "append returns the number of bytes");
    T_ASSERT_TRUE(file_has_text("/a.txt", "helloworld"), "append, no gap");
    teardown();
    return true;
}

/* a read of 0 bytes must not write into the buffer */
static bool t_read_zero_bytes_from_large_file(void)
{
    const size_t size = 100 * 1000;
    char *data = calloc(1, size);
    char *buffer = calloc(1, size);

    setup();
    memset(data, 'x', size);
    sqlfs_proc_write(fs, "/big.bin", data, size, 0, CREATE_FLAGS);
    int bytes = sqlfs_proc_read(fs, "/big.bin", buffer, 0, 0, NULL);
    T_ASSERT_INT_EQ(bytes, 0, "read returns 0");
    for (size_t i = 0; i < size; i++)
    {
        T_ASSERT_INT_EQ(buffer[i], 0, "buffer must not be changed");
    }
    teardown();
    free(data);
    free(buffer);
    return true;
}

static bool t_readlink_with_zero_size(void)
{
    char buffer[8];

    setup();
    memset(buffer, 'x', sizeof(buffer));
    sqlfs_proc_symlink(fs, "/target", "/link");
    sqlfs_proc_readlink(fs, "/link", &buffer[4], 0);
    for (size_t i = 0; i < sizeof(buffer); i++)
    {
        T_ASSERT_INT_EQ(buffer[i], 'x', "buffer must not be changed");
    }
    teardown();
    return true;
}

/* a path that is longer than PATH_MAX must give an error, not a crash */
static bool t_path_longer_than_path_max(void)
{
    const size_t length = 3 * PATH_MAX;
    char *path = calloc(1, length + 1);

    setup();
    memset(path, 'a', length);
    path[0] = '/';
    T_ASSERT_TRUE(sqlfs_proc_mkdir(fs, path, 0755) < 0, "mkdir must fail");
    teardown();
    free(path);
    return true;
}

/* the new path of the file would be too long, nothing may be renamed */
static bool t_rename_dir_to_too_long_path(void)
{
    char path[PATH_MAX];
    char new_dir[202];

    setup();
    /* "/d/aaa..." is as long as it can be */
    memset(path, 'a', sizeof(path));
    memcpy(path, "/d/", 3);
    path[PATH_MAX - 1] = '\0';
    memset(new_dir, 'b', sizeof(new_dir));
    new_dir[0] = '/';
    new_dir[201] = '\0';

    sqlfs_proc_mkdir(fs, "/d", 0755);
    write_text(path, "hello");
    T_ASSERT_TRUE(file_has_text(path, "hello"), "file was created");
    T_ASSERT_INT_EQ(sqlfs_proc_rename(fs, "/d", new_dir), -ENAMETOOLONG,
                    "rename must fail");
    T_ASSERT_TRUE(file_has_text(path, "hello"), "file must still exist");
    teardown();
    return true;
}

static bool t_truncate_to_negative_size(void)
{
    setup();
    write_text("/a.txt", "hello");
    T_ASSERT_TRUE(sqlfs_proc_truncate(fs, "/a.txt", -1) < 0, "must fail");
    T_ASSERT_TRUE(file_has_text("/a.txt", "hello"), "file is unchanged");
    teardown();
    return true;
}

static bool t_write_to_negative_offset(void)
{
    setup();
    write_text("/a.txt", "hello");
    T_ASSERT_TRUE(sqlfs_proc_write(fs, "/a.txt", "x", 1, -1000, O_RDWR) < 0,
                  "must fail");
    T_ASSERT_TRUE(file_has_text("/a.txt", "hello"), "file is unchanged");
    teardown();
    return true;
}

/* bytes in a gap must be 0, not old bytes from the stack */
static bool t_set_value_gap_is_zero(void)
{
    char big[8000];
    char buffer[200];
    key_value value;

    setup();
    memset(big, 'S', sizeof(big));
    write_text("/a.txt", "");
    write_text("/b.txt", "");

    /* leave some old data behind on the stack */
    value.data = big;
    value.size = sizeof(big);
    T_ASSERT_INT_EQ(sqlfs_set_value(fs, "/a.txt", &value, 0, sizeof(big)), 1, "1");

    value.size = 1;
    T_ASSERT_INT_EQ(sqlfs_set_value(fs, "/b.txt", &value, 100, 101), 1, "2");
    T_ASSERT_INT_EQ(sqlfs_proc_read(fs, "/b.txt", buffer, 200, 0, NULL), 101, "3");
    for (int i = 0; i < 100; i++)
    {
        T_ASSERT_INT_EQ(buffer[i], 0, "gap must be zero");
    }
    teardown();
    return true;
}

/* ---- wrong results ---- */

static bool t_rmdir_on_file_is_refused(void)
{
    setup();
    write_text("/a.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_rmdir(fs, "/a.txt"), -ENOTDIR, "rmdir");
    T_ASSERT_TRUE(file_has_text("/a.txt", "hello"), "file must still exist");
    teardown();
    return true;
}

static bool t_truncate_on_dir_is_refused(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/dir", 0755);
    T_ASSERT_INT_EQ(sqlfs_proc_truncate(fs, "/dir", 100), -EISDIR, "truncate");
    teardown();
    return true;
}

/* the data of deleted files must not stay in the database */
static bool t_del_tree_with_exclusion_deletes_data(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/dir", 0755);
    write_text("/dir/keep.txt", "hello");
    write_text("/dir/delete.txt", "secret");
    T_ASSERT_INT_EQ(sqlfs_del_tree_with_exclusion(fs, "/dir", "keep*"), 0, "1");
    char *json = sqlfs_query_json(fs, "SELECT key FROM value_data");
    T_ASSERT_STR_EQ(json, "[{\"key\":\"/dir/keep.txt\"}]", "data is deleted");
    sqlfs_free_string(json);
    teardown();
    return true;
}

static bool t_file_time_after_year_2038(void)
{
    sqlfs_stat st;

    setup();
    write_text("/a.txt", "hello");
    /* 4102444800 is the first second of the year 2100 */
    sqlfs_exec_sql(fs, "UPDATE meta_data SET mtime = 4102444800", NULL);
    T_ASSERT_INT_EQ(sqlfs_proc_getattr(fs, "/a.txt", &st), 0, "getattr");
    T_ASSERT_INT_EQ(st.st_mtime, 4102444800, "mtime");
    teardown();
    return true;
}

static bool t_utime_sets_the_time(void)
{
    struct utimbuf times = { 1000000000, 1000000000 };
    sqlfs_stat st;

    setup();
    write_text("/a.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_utime(fs, "/a.txt", &times), 0, "utime");
    T_ASSERT_INT_EQ(sqlfs_proc_getattr(fs, "/a.txt", &st), 0, "getattr");
    T_ASSERT_INT_EQ(st.st_mtime, 1000000000, "mtime");
    teardown();
    return true;
}

static bool t_statfs_sets_f_blocks(void)
{
    struct statvfs st;

    setup();
    memset(&st, 0, sizeof(st));
    T_ASSERT_INT_EQ(sqlfs_proc_statfs(fs, "/", &st), 0, "statfs");
    T_ASSERT_TRUE(st.f_blocks > 0, "f_blocks is set");
    teardown();
    return true;
}

/* a failed open must not change the number of open instances */
static bool t_failed_open_keeps_instance_count(void)
{
    sqlfs_t *broken = NULL;
    const char *broken_db = "_test_known_bugs_broken.db";

    setup();
    FILE *file = fopen(broken_db, "wb");
    for (int i = 0; i < 20000; i++)
    {
        fputc('x', file);
    }
    fclose(file);

    int rc = sqlfs_open(broken_db, &broken);
    unlink(broken_db);
    T_ASSERT_INT_EQ(rc, 0, "a broken database must not open");
    T_ASSERT_INT_EQ(sqlfs_instance_count(), 1, "one instance is still open");
    teardown();
    return true;
}

/* JSON has no infinity */
static bool t_query_json_infinity(void)
{
    setup();
    char *json = sqlfs_query_json(fs, "SELECT 9e999 AS x");
    T_ASSERT_STR_EQ(json, "[{\"x\":null}]", "valid JSON");
    sqlfs_free_string(json);
    teardown();
    return true;
}

static bool t_query_json_small_number(void)
{
    setup();
    char *json = sqlfs_query_json(fs, "SELECT 0.0000001 AS x");
    T_ASSERT_PTR_NOT_NULL(strchr(json, '1'), "number must not become 0");
    sqlfs_free_string(json);
    teardown();
    return true;
}

/* ---- threads and instances ---- */

/* the Java function detachThread() calls sqlfs_detach_thread() */
static void *thread_detaches_and_continues(void *arg)
{
    int *result = (int *)arg;
    sqlfs_stat st;

    sqlfs_proc_getattr(NULL, "/", &st);
    sqlfs_detach_thread();
    /* the old instance is closed, so sqlfs must open a new one */
    *result = sqlfs_proc_getattr(NULL, "/", &st);
    return NULL;
}

static bool t_use_database_after_detach_thread(void)
{
    pthread_t thread;
    int result = -1;

    setup();
    pthread_create(&thread, NULL, thread_detaches_and_continues, &result);
    pthread_join(thread, NULL);
    T_ASSERT_INT_EQ(result, 0, "the thread can use the database again");
    T_ASSERT_INT_EQ(sqlfs_instance_count(), 1, "only the main instance");
    teardown();
    return true;
}

/* The number of thread keys is limited, on Android to about 128. An app
 * calls this for every open, also when the password was wrong. */
static bool t_init_does_not_leak_thread_keys(void)
{
    pthread_key_t key;

    for (int i = 0; i < 2000; i++)
    {
        sqlfs_init(DB);
    }
    T_ASSERT_INT_EQ(pthread_key_create(&key, NULL), 0, "a key is still free");
    pthread_key_delete(key);
    sqlfs_destroy();
    return true;
}

/* the inode numbers of one database must not depend on another database */
static bool t_inode_is_unique_in_second_database(void)
{
    sqlfs_stat st;
    sqlfs_stat new_st;

    /* a database where the file has the inode number 1000 */
    setup();
    write_text("/a.txt", "hello");
    sqlfs_exec_sql(fs, "UPDATE meta_data SET inode = 1000 WHERE key = '/a.txt'",
                   NULL);
    sqlfs_exec_sql(fs, "UPDATE meta_data SET inode = 3 WHERE key = '/'", NULL);
    sqlfs_close(fs);

    T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "open again");
    write_text("/b.txt", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_getattr(fs, "/a.txt", &st), 0, "getattr a");
    T_ASSERT_INT_EQ(sqlfs_proc_getattr(fs, "/b.txt", &new_st), 0, "getattr b");
    T_ASSERT_TRUE(new_st.st_ino > st.st_ino, "a new file gets the next number");
    teardown();
    return true;
}

/* ---- errors of the database ---- */

/* The host does not let any file grow. This is like a full disk. The data
 * can not be stored, so write must not report success. */
static bool t_write_with_full_disk_reports_error(void)
{
    static char data[50000];
    struct rlimit limit;
    struct stat st;

    setup();
    write_text("/a.txt", "hello");
    T_ASSERT_INT_EQ(stat(DB "-wal", &st), 0, "size of the wal file");
    signal(SIGXFSZ, SIG_IGN);
    getrlimit(RLIMIT_FSIZE, &limit);
    limit.rlim_cur = (rlim_t)st.st_size + 10000;
    setrlimit(RLIMIT_FSIZE, &limit);
    int written = sqlfs_proc_write(fs, "/big.bin", data, sizeof(data), 0,
                                   CREATE_FLAGS);
    limit.rlim_cur = limit.rlim_max;
    setrlimit(RLIMIT_FSIZE, &limit);

    T_ASSERT_TRUE(file_has_text("/a.txt", "hello"), "old file is unchanged");
    T_ASSERT_INT_NE(sqlfs_proc_access(fs, "/big.bin", F_OK), 0, "was not stored");
    T_ASSERT_TRUE(written < 0, "write must report an error");
    teardown();
    return true;
}

/* A database error while a file is made shorter stopped the whole app. The
 * data of the file is gone here, this gives the same error. */
static bool t_truncate_with_missing_data_does_not_crash(void)
{
    static char data[20000];

    setup();
    sqlfs_proc_write(fs, "/a.bin", data, sizeof(data), 0, CREATE_FLAGS);
    sqlfs_exec_sql(fs, "DELETE FROM value_data", NULL);
    sqlfs_proc_truncate(fs, "/a.bin", 9000);
    teardown();
    return true;
}

/* open a database in a directory that does not exist */
static bool t_failed_open_does_not_leak_memory(void)
{
    sqlfs_t *missing = NULL;

    T_ASSERT_INT_EQ(sqlfs_open("/no/such/dir/x.db", &missing), 0, "open");
    sqlite3_int64 before = sqlite3_memory_used();
    for (int i = 0; i < 20; i++)
    {
        sqlfs_open("/no/such/dir/x.db", &missing);
    }
    T_ASSERT_INT_EQ(sqlite3_memory_used(), before, "memory in use");
    return true;
}

/* ---- encryption ---- */

#ifdef HAVE_LIBSQLCIPHER

/* else the user gets a database without any encryption */
static bool t_key_with_wrong_length_is_refused(void)
{
    const uint8_t short_key[16] = { 1, 2, 3 };
    int rc;

    delete_db();
    rc = sqlfs_open_key(DB, short_key, sizeof(short_key), &fs);
    delete_db();
    T_ASSERT_INT_EQ(rc, 0, "a key with only 16 bytes must be refused");
    return true;
}

static bool t_too_long_password_is_refused(void)
{
    char password[MAX_PASSWORD_LENGTH + 100];
    int rc;

    memset(password, 'p', sizeof(password));
    password[sizeof(password) - 1] = '\0';
    delete_db();
    rc = sqlfs_open_password(DB, password, &fs);
    delete_db();
    T_ASSERT_INT_EQ(rc, 0, "a too long password must be refused");
    return true;
}

/* every new thread opens the database with the password that is cached */
static void *thread_is_root_dir(void *arg)
{
    sqlfs_stat st;
    int *result = (int *)arg;

    *result = sqlfs_proc_getattr(NULL, "/", &st);
    return NULL;
}

static bool t_password_with_max_length_in_thread(void)
{
    char password[MAX_PASSWORD_LENGTH + 1];
    int result = -1;
    pthread_t thread;

    memset(password, 'p', sizeof(password));
    password[MAX_PASSWORD_LENGTH] = '\0';
    delete_db();
    T_ASSERT_INT_EQ(sqlfs_open_password(DB, password, &fs), 1, "open");
    pthread_create(&thread, NULL, thread_is_root_dir, &result);
    pthread_join(thread, NULL);
    T_ASSERT_INT_EQ(result, 0, "the thread can use the database");
    teardown();
    return true;
}

#endif /* HAVE_LIBSQLCIPHER */

/* ---- main ---- */

int main(void)
{
    printf(C_BOLD "\n   SQLFS  -  Known Bugs\n\n" C_RESET);

    TEST_SUITE("rename: data is lost");
    RUN_ISOLATED(t_rename_to_same_name_keeps_file);
    RUN_ISOLATED(t_failed_rename_dir_keeps_target_dir);
    RUN_ISOLATED(t_failed_rename_dir_keeps_target_file);
    RUN_ISOLATED(t_failed_rename_file_keeps_target_dir);
    RUN_ISOLATED(t_rename_dir_to_empty_dir_is_refused);
    RUN_ISOLATED(t_rename_dir_into_itself_is_refused);
    SUITE_END();

    TEST_SUITE("names with * ? [ ]");
    RUN_ISOLATED(t_readdir_with_brackets_in_name);
    RUN_ISOLATED(t_rmdir_with_brackets_in_name);
    RUN_ISOLATED(t_rename_dir_with_brackets_in_name);
    RUN_ISOLATED(t_rename_dir_with_star_in_name);
    RUN_ISOLATED(t_del_tree_with_star_in_name);
    SUITE_END();

    TEST_SUITE("memory errors");
    RUN_ISOLATED(t_append_with_offset_behind_the_end);
    RUN_ISOLATED(t_read_zero_bytes_from_large_file);
    RUN_ISOLATED(t_readlink_with_zero_size);
    RUN_ISOLATED(t_path_longer_than_path_max);
    RUN_ISOLATED(t_rename_dir_to_too_long_path);
    RUN_ISOLATED(t_truncate_to_negative_size);
    RUN_ISOLATED(t_write_to_negative_offset);
    RUN_ISOLATED(t_set_value_gap_is_zero);
    SUITE_END();

    TEST_SUITE("wrong results");
    RUN_ISOLATED(t_rmdir_on_file_is_refused);
    RUN_ISOLATED(t_truncate_on_dir_is_refused);
    RUN_ISOLATED(t_del_tree_with_exclusion_deletes_data);
    RUN_ISOLATED(t_file_time_after_year_2038);
    RUN_ISOLATED(t_utime_sets_the_time);
    RUN_ISOLATED(t_statfs_sets_f_blocks);
    RUN_ISOLATED(t_failed_open_keeps_instance_count);
    RUN_ISOLATED(t_query_json_infinity);
    RUN_ISOLATED(t_query_json_small_number);
    SUITE_END();

    TEST_SUITE("threads and instances");
    RUN_ISOLATED(t_use_database_after_detach_thread);
    RUN_ISOLATED(t_init_does_not_leak_thread_keys);
    RUN_ISOLATED(t_inode_is_unique_in_second_database);
    SUITE_END();

    TEST_SUITE("errors of the database");
    RUN_ISOLATED(t_write_with_full_disk_reports_error);
    RUN_ISOLATED(t_truncate_with_missing_data_does_not_crash);
    RUN_ISOLATED(t_failed_open_does_not_leak_memory);
    SUITE_END();

#ifdef HAVE_LIBSQLCIPHER
    TEST_SUITE("encryption");
    RUN_ISOLATED(t_key_with_wrong_length_is_refused);
    RUN_ISOLATED(t_too_long_password_is_refused);
    RUN_ISOLATED(t_password_with_max_length_in_thread);
    SUITE_END();
#endif

    return test_summary("Known Bugs");
}
