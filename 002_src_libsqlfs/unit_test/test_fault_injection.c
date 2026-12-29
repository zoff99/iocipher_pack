/*
 * test_fault_injection.c - make the calls to SQLite fail on purpose.
 *
 * Errors like "disk full" or "database is busy" are rare, so the code that
 * handles them is normally never tested. Here every operation of sqlfs is
 * repeated many times. The first time the 1st call to SQLite fails, the next
 * time the 2nd call, and so on, until every single call has failed once.
 *
 * To do this, sqlfs.c is not linked but included into this file. Before
 * that, macros replace some SQLite functions with the fault_...() functions
 * below. So sqlfs.c itself does not need any changes. The internal (static)
 * functions of sqlfs.c can be tested here too.
 */

/* Switch assert() off: some errors would stop the program there, and the
 * code behind it would never be tested. */
#ifndef NDEBUG
# define NDEBUG
#endif

#ifdef HAVE_LIBSQLCIPHER
# ifndef SQLITE_HAS_CODEC
#  define SQLITE_HAS_CODEC 1
# endif
#endif

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include "sqlite3.h"
#include "test_framework.h"

/* ============================================================
 *  Fault injection
 * ============================================================ */

/* which kind of calls can fail (these numbers can be combined) */
#define FAIL_STEP    1
#define FAIL_PREPARE 2
#define FAIL_BIND    4
#define FAIL_CLOSE   8
#define FAIL_KEY     16
#define FAIL_STAT    32

static int fault_kinds = 0;       /* 0 = nothing fails */
static int fault_first = 0;       /* the number of the first call that fails */
static int fault_repeat = 0;      /* how many calls fail one after the other */
static int fault_code = 0;        /* the error code that is returned */
static int fault_call_count = 0;  /* calls since start_faults() */
static int fault_hit_count = 0;   /* calls that have failed */

static void start_faults(int kinds, int first, int repeat, int code)
{
    fault_kinds = kinds;
    fault_first = first;
    fault_repeat = repeat;
    fault_code = code;
    fault_call_count = 0;
    fault_hit_count = 0;
}

static void stop_faults(void)
{
    fault_kinds = 0;
}

/* returns true if this call must fail */
static bool must_fail(int kind)
{
    if ((fault_kinds & kind) == 0)
    {
        return false;
    }
    fault_call_count++;
    if (fault_call_count < fault_first
        || fault_call_count >= fault_first + fault_repeat)
    {
        return false;
    }
    fault_hit_count++;
    return true;
}

static int fault_step(sqlite3_stmt *stmt)
{
    if (must_fail(FAIL_STEP))
    {
        /* When a real commit fails, SQLite does a rollback. Only if the
         * database is busy, the transaction stays open. */
        const char *sql = sqlite3_sql(stmt);   /* NULL if stmt is NULL */
        if (sql != NULL && strcmp(sql, "commit;") == 0
            && fault_code != SQLITE_BUSY)
        {
            sqlite3_exec(sqlite3_db_handle(stmt), "ROLLBACK", NULL, NULL, NULL);
        }
        return fault_code;
    }
    return sqlite3_step(stmt);
}

static int fault_prepare(sqlite3 *db, const char *sql, int length,
                         sqlite3_stmt **stmt, const char **tail)
{
    if (must_fail(FAIL_PREPARE))
    {
        *stmt = NULL;
        return fault_code;
    }
    return sqlite3_prepare_v2(db, sql, length, stmt, tail);
}

/* sqlfs keeps prepared statements. Say that they are too old, so that sqlfs
 * prepares them again and this can fail. */
static int fault_expired(sqlite3_stmt *stmt)
{
    if (fault_kinds & FAIL_PREPARE)
    {
        return 1;
    }
    return sqlite3_expired(stmt);
}

static int fault_bind_text(sqlite3_stmt *stmt, int index, const char *text)
{
    if (must_fail(FAIL_BIND))
    {
        /* SQLite deletes the old value first, also if there is an error */
        sqlite3_bind_null(stmt, index);
        return fault_code;
    }
    return sqlite3_bind_text(stmt, index, text, -1, SQLITE_STATIC);
}

static int fault_close(sqlite3 *db)
{
    if (must_fail(FAIL_CLOSE))
    {
        /* sqlfs gives up after 3 tries, really close it then: else the
         * database would stay open until the end of this program */
        if (fault_hit_count == 3)
        {
            sqlite3_close(db);
        }
        return fault_code;
    }
    return sqlite3_close(db);
}

#ifdef HAVE_LIBSQLCIPHER
static int fault_key(sqlite3 *db, const void *key, int length)
{
    if (must_fail(FAIL_KEY))
    {
        return fault_code;
    }
    return sqlite3_key(db, key, length);
}

static int fault_rekey(sqlite3 *db, const void *key, int length)
{
    if (must_fail(FAIL_KEY))
    {
        return fault_code;
    }
    return sqlite3_rekey(db, key, length);
}
#endif

static int fault_stat(const char *path, struct stat *st)
{
    if (must_fail(FAIL_STAT))
    {
        errno = EIO;
        return -1;
    }
    return stat(path, st);
}

static int fault_statvfs(const char *path, struct statvfs *st)
{
    if (must_fail(FAIL_STAT))
    {
        errno = EIO;
        return -1;
    }
    return statvfs(path, st);
}

/* this process is in the groups 100, 200 and 300 */
static int fake_getgroups(int size, gid_t *list)
{
    if (size >= 3)
    {
        list[0] = 100;
        list[1] = 200;
        list[2] = 300;
    }
    return 3;
}

/* from here on sqlfs.c uses the functions above */
#define sqlite3_step(a) fault_step(a)
#define sqlite3_prepare(a, b, c, d, e) fault_prepare(a, b, c, d, e)
#define sqlite3_prepare_v2(a, b, c, d, e) fault_prepare(a, b, c, d, NULL)
#define sqlite3_expired(a) fault_expired(a)
#define sqlite3_bind_text(a, b, c, d, e) fault_bind_text(a, b, c)
#define sqlite3_close(a) fault_close(a)
#define sqlite3_key(a, b, c) fault_key(a, b, c)
#define sqlite3_rekey(a, b, c) fault_rekey(a, b, c)
#define stat(a, b) fault_stat(a, b)
#define statvfs(a, b) fault_statvfs(a, b)
#define getgroups(a, b) fake_getgroups(a, b)

/* the Fil-C run replaces this name, but here the real function is needed */
#undef sqlfs_open

#include "../sqlfs.c"

/* the tests below use the real functions again */
#undef sqlite3_step
#undef sqlite3_prepare
#undef sqlite3_prepare_v2
#undef sqlite3_bind_text
#undef sqlite3_close

/* ============================================================
 *  Helpers
 * ============================================================ */

#define DB "_test_fault_injection.db"
#define PASSWORD "fault-injection"
#define CREATE_FLAGS (O_RDWR | O_CREAT)

static sqlfs_t *fs;
static char big_data[40000];
static char read_buffer[40000];

static void delete_db(void)
{
    unlink(DB);
    unlink(DB "-wal");
    unlink(DB "-shm");
    unlink(DB "-journal");
}

/* open the database, with encryption if SQLCipher is used */
static int open_db(void)
{
#ifdef HAVE_LIBSQLCIPHER
    return sqlfs_open_password(DB, PASSWORD, &fs);
#else
    return sqlfs_open(DB, &fs);
#endif
}

static void setup(void)
{
    stop_faults();
    delete_db();
    memset(big_data, 'q', sizeof(big_data));
    open_db();
}

static void teardown(void)
{
    stop_faults();
    sqlfs_close(fs);
    delete_db();
}

static void write_text(const char *path, const char *text)
{
    sqlfs_proc_write(fs, path, text, strlen(text), 0, CREATE_FLAGS);
}

/* Delete everything and create the same files again. This is much faster
 * than opening a new database. */
static void create_test_files(void)
{
    /* A failed call can leave a transaction open. Start clean. */
    if (!sqlite3_get_autocommit(fs->db))
    {
        sqlite3_exec(fs->db, "ROLLBACK", NULL, NULL, NULL);
    }
    fs->transaction_level = 0;
    fs->in_transaction = 0;

    sqlite3_exec(fs->db, "DELETE FROM meta_data WHERE key != '/'", NULL, NULL, NULL);
    sqlite3_exec(fs->db, "DELETE FROM value_data", NULL, NULL, NULL);
    sqlfs_proc_write(fs, "/file", big_data, 25000, 0, CREATE_FLAGS);
    write_text("/file2", "hello");
    write_text("/dir/one", "1");
    write_text("/dir/two", "2");
    write_text("/dir/sub/three", "3");
    sqlfs_proc_mkdir(fs, "/empty", 0755);
    sqlfs_proc_symlink(fs, "/file", "/link");

    /* Files in a directory that does not exist. Older versions of sqlfs
     * could leave this behind. */
    sqlite3_exec(fs->db, "INSERT INTO meta_data (key, type) "
                 "VALUES ('/broken/one', 'blob'), ('/broken/two', 'blob')",
                 NULL, NULL, NULL);
}

static int ignore_entry(void *buf, const char *name, const struct stat *st,
                        off_t off)
{
    return 0;
}

static int stop_at_first_entry(void *buf, const char *name,
                               const struct stat *st, off_t off)
{
    return 1;
}

/* ============================================================
 *  The operations. All return 0 or more on success and a
 *  negative number on error.
 * ============================================================ */

static int do_getattr(void)
{
    sqlfs_stat st;
    return sqlfs_proc_getattr(fs, "/dir/sub/three", &st);
}

static int do_access(void)
{
    return sqlfs_proc_access(fs, "/file", R_OK);
}

/* not as root, so that the owner and the mode of the file are read too */
static int do_access_as_user(void)
{
    fs->uid = 1000;
    int rc = sqlfs_proc_access(fs, "/file", F_OK);
    fs->uid = 0;
    return rc;
}

static int do_read(void)
{
    return sqlfs_proc_read(fs, "/file", read_buffer, 20000, 100, NULL);
}

static int do_write_new_file(void)
{
    return sqlfs_proc_write(fs, "/new1/new2/file", big_data, 25000, 0, CREATE_FLAGS);
}

static int do_write_inside_file(void)
{
    return sqlfs_proc_write(fs, "/file", big_data, 17000, 5000, O_RDWR);
}

static int do_write_behind_end(void)
{
    return sqlfs_proc_write(fs, "/file", big_data, 100, 39000, O_RDWR);
}

static int do_append(void)
{
    return sqlfs_proc_write(fs, "/file", big_data, 100, 0, O_RDWR | O_APPEND);
}

static int do_truncate_shorter(void)
{
    return sqlfs_proc_truncate(fs, "/file", 9000);
}

static int do_truncate_longer(void)
{
    return sqlfs_proc_truncate(fs, "/file", 40000);
}

static int do_mkdir(void)
{
    return sqlfs_proc_mkdir(fs, "/new", 0755);
}

static int do_mknod(void)
{
    return sqlfs_proc_mknod(fs, "/new", S_IFREG | 0644, 0);
}

static int do_create(void)
{
    struct fuse_file_info fi = { 0 };
    return sqlfs_proc_create(fs, "/new", 0644, &fi);
}

static int do_open_new_file(void)
{
    struct fuse_file_info fi = { 0 };
    fi.flags = CREATE_FLAGS;
    return sqlfs_proc_open(fs, "/new", &fi);
}

static int do_open_for_reading(void)
{
    struct fuse_file_info fi = { 0 };
    fi.flags = O_RDONLY;
    return sqlfs_proc_open(fs, "/file", &fi);
}

static int do_open_and_truncate(void)
{
    struct fuse_file_info fi = { 0 };
    fi.flags = O_RDWR | O_TRUNC;
    return sqlfs_proc_open(fs, "/file", &fi);
}

static int do_unlink(void)
{
    return sqlfs_proc_unlink(fs, "/file");
}

static int do_rmdir(void)
{
    return sqlfs_proc_rmdir(fs, "/empty");
}

static int do_rename_file(void)
{
    return sqlfs_proc_rename(fs, "/file", "/file2");
}

static int do_rename_dir(void)
{
    return sqlfs_proc_rename(fs, "/dir", "/new");
}

/* There are entries below "/broken", but "/broken" itself does not exist, see
 * create_test_files(). Rename must replace them. */
static int do_rename_dir_over_old_entries(void)
{
    return sqlfs_proc_rename(fs, "/dir", "/broken");
}

static int do_symlink(void)
{
    return sqlfs_proc_symlink(fs, "/file", "/link2");
}

static int do_readlink(void)
{
    return sqlfs_proc_readlink(fs, "/link", read_buffer, 100);
}

static int do_chmod(void)
{
    return sqlfs_proc_chmod(fs, "/file", 0600);
}

static int do_chown(void)
{
    return sqlfs_proc_chown(fs, "/file", 1, 1);
}

static int do_utime(void)
{
    struct utimbuf times = { 5, 5 };
    return sqlfs_proc_utime(fs, "/file", &times);
}

static int do_readdir(void)
{
    return sqlfs_proc_readdir(fs, "/dir", NULL, ignore_entry, 0, NULL);
}

static int do_list_keys(void)
{
    return sqlfs_list_keys(fs, "/dir/*", NULL, ignore_entry);
}

static int do_del_tree(void)
{
    return sqlfs_del_tree(fs, "/dir");
}

static int do_del_tree_with_exclusion(void)
{
    return sqlfs_del_tree_with_exclusion(fs, "/dir", "one");
}

static int do_del_tree_with_unused_exclusion(void)
{
    return sqlfs_del_tree_with_exclusion(fs, "/dir", "missing");
}

/* the next functions return 1 on success, here this must be 0 or more */

static int do_get_value(void)
{
    key_value value = { read_buffer, 20000 };
    return sqlfs_get_value(fs, "/file", &value, 0, 20000) - 1;
}

static int do_set_value(void)
{
    key_value value = { big_data, 20000 };
    return sqlfs_set_value(fs, "/file", &value, 0, 20000) - 1;
}

static int do_get_attr(void)
{
    key_attr attr;
    memset(&attr, 0, sizeof(attr));
    int rc = sqlfs_get_attr(fs, "/file", &attr);
    clean_attr(&attr);
    return rc - 1;
}

static int do_set_attr(void)
{
    key_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.path = "/file";
    attr.type = TYPE_BLOB;
    attr.size = 25000;
    return sqlfs_set_attr(fs, "/file", &attr) - 1;
}

static int do_set_type(void)
{
    int rc = sqlfs_set_type(fs, "/file", TYPE_INT);
    return (rc == 1) ? 0 : -1;   /* 2 means "busy" */
}

static int do_transaction(void)
{
    int begin = sqlfs_begin_transaction(fs);
    write_text("/file2", "in transaction");
    int complete = sqlfs_complete_transaction(fs, 1);
    return (begin == 1 && complete == 1) ? 0 : -1;
}

static int do_break_transaction(void)
{
    int begin = sqlfs_begin_transaction(fs);
    int rc = sqlfs_break_transaction(fs);
    sqlfs_complete_transaction(fs, 0);
    return (begin == 1 && rc == 1) ? 0 : -1;
}

/* sqlfs_compact() must first finish the open transaction */
static int do_compact(void)
{
    sqlfs_begin_transaction(fs);
    return -sqlfs_compact(fs);
}

static int do_query_json(void)
{
    char *json = sqlfs_query_json(fs, "SELECT key FROM meta_data");
    if (json == NULL)
    {
        return -1;
    }
    sqlfs_free_string(json);
    return 0;
}

typedef struct
{
    const char *name;
    int (*function)(void);
} operation_t;

static const operation_t operations[] =
{
    { "getattr",                       do_getattr },
    { "access",                        do_access },
    { "access as user",                do_access_as_user },
    { "read",                          do_read },
    { "write new file",                do_write_new_file },
    { "write inside file",             do_write_inside_file },
    { "write behind end",              do_write_behind_end },
    { "append",                        do_append },
    { "truncate shorter",              do_truncate_shorter },
    { "truncate longer",               do_truncate_longer },
    { "mkdir",                         do_mkdir },
    { "mknod",                         do_mknod },
    { "create",                        do_create },
    { "open new file",                 do_open_new_file },
    { "open for reading",              do_open_for_reading },
    { "open and truncate",             do_open_and_truncate },
    { "unlink",                        do_unlink },
    { "rmdir",                         do_rmdir },
    { "rename file",                   do_rename_file },
    { "rename dir",                    do_rename_dir },
    { "rename dir over old entries",   do_rename_dir_over_old_entries },
    { "symlink",                       do_symlink },
    { "readlink",                      do_readlink },
    { "chmod",                         do_chmod },
    { "chown",                         do_chown },
    { "utime",                         do_utime },
    { "readdir",                       do_readdir },
    { "list_keys",                     do_list_keys },
    { "del_tree",                      do_del_tree },
    { "del_tree_with_exclusion",       do_del_tree_with_exclusion },
    { "del_tree_with_unused_exclusion", do_del_tree_with_unused_exclusion },
    { "get_value",                     do_get_value },
    { "set_value",                     do_set_value },
    { "get_attr",                      do_get_attr },
    { "set_attr",                      do_set_attr },
    { "set_type",                      do_set_type },
    { "transaction",                   do_transaction },
    { "break transaction",             do_break_transaction },
    { "compact",                       do_compact },
    { "query_json",                    do_query_json },
};

#define OPERATION_COUNT ((int)(sizeof(operations) / sizeof(operations[0])))

/* no operation needs more calls than this */
#define MAX_CALLS 1000

/* ============================================================
 *  Tests: every call fails once
 * ============================================================ */

/* returns true if the database is healthy and sqlfs can use it */
static bool check_database(void)
{
    create_test_files();
    char *json = sqlfs_query_json(fs, "PRAGMA integrity_check");
    T_ASSERT_STR_EQ(json, "[{\"integrity_check\":\"ok\"}]", "integrity_check");
    sqlfs_free_string(json);
    int bytes = sqlfs_proc_read(fs, "/file", read_buffer, 25000, 0, NULL);
    T_ASSERT_INT_EQ(bytes, 25000, "the file can be read");
    T_ASSERT_TRUE(memcmp(read_buffer, big_data, 25000) == 0, "content");
    return true;
}

/* Run all operations, each one again and again. In every round another call
 * fails, until the operation is finished before any call has failed. */
static bool fail_every_call_once(int kinds, int repeat, int code)
{
    setup();
    for (int i = 0; i < OPERATION_COUNT; i++)
    {
        int call = 1;

        while (call < MAX_CALLS)
        {
            create_test_files();
            start_faults(kinds, call, repeat, code);
            int rc = operations[i].function();
            stop_faults();
            if (fault_hit_count == 0)
            {
                /* nothing has failed, so this round must be a success */
                T_ASSERT_TRUE(rc >= 0, operations[i].name);
                break;
            }
            call++;
        }
        T_ASSERT_TRUE(call < MAX_CALLS, "the operation never ends");
        if (!check_database())
        {
            printf("    after operation: %s\n", operations[i].name);
            return false;
        }
    }
    teardown();
    return true;
}

static bool t_step_fails_with_io_error(void)
{
    return fail_every_call_once(FAIL_STEP, 1, SQLITE_IOERR);
}

/* sqlfs tries it 10 times when the database is busy */
static bool t_step_fails_with_busy(void)
{
    return fail_every_call_once(FAIL_STEP, 10, SQLITE_BUSY);
}

/* the last of the 10 tries works */
static bool t_step_is_busy_for_a_short_time(void)
{
    return fail_every_call_once(FAIL_STEP, 9, SQLITE_BUSY);
}

static bool t_prepare_fails(void)
{
    return fail_every_call_once(FAIL_PREPARE, 1, SQLITE_NOMEM);
}

static bool t_bind_fails(void)
{
    return fail_every_call_once(FAIL_BIND, 1, SQLITE_NOMEM);
}

/* everything fails from one call on, like after a disk was removed */
static bool t_all_following_calls_fail(void)
{
    return fail_every_call_once(FAIL_STEP | FAIL_PREPARE, 1000000, SQLITE_IOERR);
}

/* ============================================================
 *  Tests: an operation is done completely or not at all
 * ============================================================ */

/* These operations start and finish transactions on their own. Then it
 * depends on the caller what is stored. */
static bool controls_transaction(int operation)
{
    int (*function)(void) = operations[operation].function;
    return function == do_transaction || function == do_break_transaction
           || function == do_compact;
}

/* All files and their data as one string. Without the times and the inode
 * numbers, because these are different every time. */
static char *get_all_content(void)
{
    return sqlfs_query_json(fs,
        "SELECT m.key, m.type, m.mode, m.uid, m.gid, m.size, "
        "(SELECT count(*) || ' ' || sum(length(data_block)) "
        " FROM value_data v WHERE v.key = m.key) AS data "
        "FROM meta_data m ORDER BY m.key");
}

/* Let every call fail once. If the operation reports an error, then nothing
 * may have changed. If it reports success, then everything must be done. */
static bool check_all_or_nothing(int kinds, int repeat, int code)
{
    int wrong_errors = 0;
    int wrong_successes = 0;

    setup();
    for (int i = 0; i < OPERATION_COUNT; i++)
    {
        if (controls_transaction(i))
        {
            continue;
        }

        /* what the database looks like before and after the operation */
        create_test_files();
        char *before = get_all_content();
        operations[i].function();
        char *after = get_all_content();

        for (int call = 1; call < MAX_CALLS; call++)
        {
            create_test_files();
            start_faults(kinds, call, repeat, code);
            int rc = operations[i].function();
            stop_faults();
            if (fault_hit_count == 0)
            {
                break;
            }

            char *now = get_all_content();
            if (rc < 0 && strcmp(now, before) != 0)
            {
                wrong_errors++;
            }
            if (rc >= 0 && strcmp(now, after) != 0)
            {
                wrong_successes++;
            }
            sqlfs_free_string(now);
        }
        sqlfs_free_string(before);
        sqlfs_free_string(after);
    }
    teardown();
    T_ASSERT_INT_EQ(wrong_successes, 0, "success was reported, but data is missing");
    T_ASSERT_INT_EQ(wrong_errors, 0, "an error was reported, but data has changed");
    return true;
}

static bool t_all_or_nothing_with_io_error(void)
{
    return check_all_or_nothing(FAIL_STEP, 1, SQLITE_IOERR);
}

static bool t_all_or_nothing_with_full_disk(void)
{
    return check_all_or_nothing(FAIL_STEP, 1, SQLITE_FULL);
}

static bool t_all_or_nothing_with_busy(void)
{
    return check_all_or_nothing(FAIL_STEP, 10, SQLITE_BUSY);
}

static bool t_all_or_nothing_when_prepare_fails(void)
{
    return check_all_or_nothing(FAIL_PREPARE, 1, SQLITE_NOMEM);
}

/* After an operation no transaction may be open. Else all changes that are
 * made later are never stored, or they block all other threads. */
static bool t_no_transaction_is_left_open(void)
{
    int left_open = 0;

    setup();
    for (int i = 0; i < OPERATION_COUNT; i++)
    {
        for (int call = 1; call < MAX_CALLS && !controls_transaction(i); call++)
        {
            create_test_files();
            start_faults(FAIL_STEP, call, 10, SQLITE_BUSY);
            operations[i].function();
            stop_faults();
            if (fault_hit_count == 0)
            {
                break;
            }
            if (fs->transaction_level != 0 || !sqlite3_get_autocommit(fs->db))
            {
                left_open++;
            }
        }
    }
    teardown();
    T_ASSERT_INT_EQ(left_open, 0, "the transaction is still open");
    return true;
}

/* After some errors SQLite ends the transaction on its own. The changes
 * that follow must not be stored without the changes before the error. */
static bool t_transaction_was_ended_by_sqlite(void)
{
    setup();
    create_test_files();
    char *before = get_all_content();

    /* the next change notices it */
    T_ASSERT_INT_EQ(sqlfs_begin_transaction(fs), 1, "begin");
    T_ASSERT_INT_EQ(sqlfs_proc_unlink(fs, "/file2"), 0, "first change");
    sqlite3_exec(fs->db, "ROLLBACK", NULL, NULL, NULL);
    T_ASSERT_INT_EQ(sqlfs_proc_mkdir(fs, "/new", 0755), -EIO, "second change");
    T_ASSERT_INT_EQ(sqlfs_complete_transaction(fs, 1), 0, "complete");

    /* there is no other change, then complete notices it */
    T_ASSERT_INT_EQ(sqlfs_begin_transaction(fs), 1, "begin");
    T_ASSERT_INT_EQ(sqlfs_proc_unlink(fs, "/file2"), 0, "only change");
    sqlite3_exec(fs->db, "ROLLBACK", NULL, NULL, NULL);
    T_ASSERT_INT_EQ(sqlfs_complete_transaction(fs, 1), 0, "complete");

    char *after = get_all_content();
    T_ASSERT_STR_EQ(after, before, "nothing was stored");
    sqlfs_free_string(before);
    sqlfs_free_string(after);
    teardown();
    return true;
}

/* ============================================================
 *  Tests: open and close
 * ============================================================ */

static bool t_open_fails(void)
{
    int call = 1;

    stop_faults();
    delete_db();
    while (call < MAX_CALLS)
    {
        fs = NULL;
        start_faults(FAIL_STEP | FAIL_PREPARE | FAIL_KEY, call, 1, SQLITE_IOERR);
        int rc = open_db();
        stop_faults();
        T_ASSERT_TRUE((rc == 1) == (fs != NULL), "result and pointer");
        if (rc == 1)
        {
            sqlfs_close(fs);
        }
        else
        {
            sqlfs_destroy();
        }
        T_ASSERT_INT_EQ(sqlfs_instance_count(), 0, "nothing is open");
        delete_db();
        if (fault_hit_count == 0)
        {
            T_ASSERT_INT_EQ(rc, 1, "open works without a fault");
            break;
        }
        call++;
    }
    T_ASSERT_TRUE(call > 1, "at least one call has failed");
    return true;
}

/* without a file name SQLite uses a temporary database */
static bool t_open_without_file_name(void)
{
    stop_faults();
    T_ASSERT_INT_EQ(sqlfs_open("", &fs), 1, "open");
    write_text("/file", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_read(fs, "/file", read_buffer, 5, 0, NULL), 5, "read");
    T_ASSERT_INT_EQ(sqlfs_close(fs), 1, "close");
    return true;
}

/* functions that get NULL open the database, this can fail too */
static bool t_no_instance_for_this_thread(void)
{
    stop_faults();
    delete_db();
    sqlfs_init(DB);
    start_faults(FAIL_STEP | FAIL_PREPARE, 1, 1000000, SQLITE_IOERR);
    int exec_rc = sqlfs_exec_sql(NULL, "SELECT 1", NULL);
    int compact_rc = sqlfs_compact(NULL);
    char *json = sqlfs_query_json(NULL, "SELECT 1");
    stop_faults();
    sqlfs_destroy();
    delete_db();
    T_ASSERT_INT_EQ(exec_rc, SQLITE_ERROR, "exec_sql");
    T_ASSERT_INT_EQ(compact_rc, SQLITE_ERROR, "compact");
    T_ASSERT_PTR_NULL(json, "query_json");
    return true;
}

/* A new thread has to open the database first. If this fails, then all
 * operations must return an error. */
static bool t_operations_when_database_can_not_be_opened(void)
{
    int successes = 0;

    stop_faults();
    delete_db();
    sqlfs_init(DB);
    fs = NULL;   /* now every operation has to open the database */
    for (int i = 0; i < OPERATION_COUNT; i++)
    {
        if (controls_transaction(i) || operations[i].function == do_access_as_user)
        {
            continue;   /* these need an open database */
        }
        start_faults(FAIL_STEP | FAIL_PREPARE, 1, 1000000, SQLITE_IOERR);
        if (operations[i].function() >= 0)
        {
            successes++;
        }
        stop_faults();
    }
    sqlfs_destroy();
    delete_db();
    T_ASSERT_INT_EQ(successes, 0, "all operations return an error");
    T_ASSERT_INT_EQ(sqlfs_instance_count(), 0, "nothing is open");
    return true;
}

static bool t_close_is_busy(void)
{
    /* 1: the second try works, 3: all tries fail */
    for (int repeat = 1; repeat <= 3; repeat = repeat + 2)
    {
        setup();
        write_text("/file", "hello");
        start_faults(FAIL_CLOSE, 1, repeat, SQLITE_BUSY);
        int rc = sqlfs_close(fs);
        stop_faults();
        T_ASSERT_INT_EQ(rc, 1, "close");
        T_ASSERT_INT_EQ(fault_hit_count, repeat, "sqlfs tried it again");

        T_ASSERT_INT_EQ(open_db(), 1, "open again");
        T_ASSERT_INT_EQ(sqlfs_proc_read(fs, "/file", read_buffer, 5, 0, NULL),
                        5, "the file is still there");
        teardown();
    }
    return true;
}

static bool t_finalize_twice_is_safe(void)
{
    setup();
    sqlfs_t_finalize(NULL);

    /* this instance is closed by someone else right now */
    fs->finalized = 1;
    sqlfs_t_finalize(fs);
    T_ASSERT_INT_EQ(sqlfs_instance_count(), 1, "the instance is still open");

    /* close_all() must not close it either, put it back afterwards */
    sqlfs_close_all();
    T_ASSERT_INT_EQ(sqlfs_instance_count(), 1, "the instance is still open");
    fs->finalized = 0;
    teardown();
    return true;
}

/* ============================================================
 *  Tests: permissions
 *
 *  sqlfs always works as root (uid 0), so the permission checks
 *  are normally skipped. Here the uid is changed.
 * ============================================================ */

#define OWNER_UID 1000
#define OTHER_UID 2000

/* "/secret" gets the given owner, group and mode */
static void create_secret(int uid, int gid, int mode)
{
    fs->uid = 0;
    fs->gid = 0;
    create_test_files();
    write_text("/secret", "hello");
    sqlfs_proc_chmod(fs, "/secret", mode);
    sqlfs_proc_chown(fs, "/secret", uid, gid);
}

/* returns the result of access() as a string, for example "rw-" */
static const char *get_rights(int uid, int gid)
{
    static char rights[4];

    fs->uid = uid;
    fs->gid = gid;
    rights[0] = (sqlfs_proc_access(fs, "/secret", R_OK) == 0) ? 'r' : '-';
    rights[1] = (sqlfs_proc_access(fs, "/secret", W_OK) == 0) ? 'w' : '-';
    rights[2] = (sqlfs_proc_access(fs, "/secret", X_OK) == 0) ? 'x' : '-';
    rights[3] = '\0';
    fs->uid = 0;
    fs->gid = 0;
    return rights;
}

static bool t_permissions_for_all_modes(void)
{
    setup();
    for (int mode = 0; mode <= 0777; mode = mode + 1)
    {
        char owner[4];
        char group[4];
        char other[4];

        /* only a few modes: all with the same digit twice, like 0755 */
        if ((mode & 7) != ((mode >> 3) & 7))
        {
            continue;
        }
        snprintf(owner, 4, "%c%c%c", (mode & 0400) ? 'r' : '-',
                 (mode & 0200) ? 'w' : '-', (mode & 0100) ? 'x' : '-');
        snprintf(group, 4, "%c%c%c", (mode & 0040) ? 'r' : '-',
                 (mode & 0020) ? 'w' : '-', (mode & 0010) ? 'x' : '-');
        snprintf(other, 4, "%c%c%c", (mode & 0004) ? 'r' : '-',
                 (mode & 0002) ? 'w' : '-', (mode & 0001) ? 'x' : '-');

        create_secret(OWNER_UID, 50, mode);
        T_ASSERT_STR_EQ(get_rights(OWNER_UID, 1), owner, "owner");
        T_ASSERT_STR_EQ(get_rights(OTHER_UID, 50), group, "group");
        T_ASSERT_STR_EQ(get_rights(OTHER_UID, 1), other, "other");
        T_ASSERT_TRUE(sqlfs_proc_access(fs, "/secret", R_OK) == 0, "root");
    }
    teardown();
    return true;
}

/* the group 200 is one of the additional groups of this process */
static bool t_permissions_of_additional_group(void)
{
    setup();
    create_secret(OWNER_UID, 200, 0640);
    T_ASSERT_STR_EQ(get_rights(OTHER_UID, 1), "r--", "additional group");
    create_secret(OWNER_UID, 400, 0640);
    T_ASSERT_STR_EQ(get_rights(OTHER_UID, 1), "---", "another group");
    teardown();
    return true;
}

static bool t_operations_without_permission(void)
{
    key_attr attr;
    key_value value = { read_buffer, 5 };
    struct utimbuf times = { 5, 5 };

    setup();
    create_secret(OWNER_UID, 50, 0600);
    fs->uid = OTHER_UID;
    fs->gid = 1;
    /* else "/" itself can not be used */
    sqlite3_exec(fs->db, "UPDATE meta_data SET mode = mode | 511 WHERE key = '/'",
                 NULL, NULL, NULL);

    memset(&attr, 0, sizeof(attr));
    T_ASSERT_INT_EQ(sqlfs_proc_read(fs, "/secret", read_buffer, 5, 0, NULL), -EACCES, "read");
    T_ASSERT_INT_EQ(sqlfs_proc_write(fs, "/secret", "x", 1, 0, O_RDWR), -EACCES, "write");
    T_ASSERT_INT_EQ(sqlfs_proc_truncate(fs, "/secret", 0), -EACCES, "truncate");
    T_ASSERT_INT_EQ(sqlfs_proc_chmod(fs, "/secret", 0777), -EACCES, "chmod");
    T_ASSERT_INT_EQ(sqlfs_proc_chown(fs, "/secret", 1, 1), -EACCES, "chown");
    T_ASSERT_INT_EQ(sqlfs_proc_utime(fs, "/secret", &times), -EACCES, "utime");
    T_ASSERT_INT_EQ(sqlfs_get_attr(fs, "/secret", &attr), -2, "get_attr");
    T_ASSERT_INT_EQ(sqlfs_get_value(fs, "/secret", &value, 0, 5), 0, "get_value");
    T_ASSERT_INT_EQ(sqlfs_set_value(fs, "/secret", &value, 0, 5), 0, "set_value");
    T_ASSERT_INT_EQ(sqlfs_proc_access(fs, "/missing", R_OK), -ENOENT, "missing");

    /* a file in a directory that can not be used */
    fs->uid = 0;
    write_text("/dir/secret", "hello");
    sqlfs_proc_chmod(fs, "/dir", 0600);
    fs->uid = OTHER_UID;
    T_ASSERT_INT_EQ(sqlfs_get_attr(fs, "/dir/secret", &attr), -2, "get_attr in dir");
    T_ASSERT_INT_EQ(sqlfs_proc_mkdir(fs, "/dir/new", 0755), -EACCES, "mkdir in dir");
    T_ASSERT_INT_EQ(sqlfs_proc_unlink(fs, "/dir/secret"), -EACCES, "unlink in dir");

    /* nothing was changed */
    fs->uid = 0;
    T_ASSERT_INT_EQ(sqlfs_proc_read(fs, "/secret", read_buffer, 10, 0, NULL), 5, "size");
    T_ASSERT_TRUE(memcmp(read_buffer, "hello", 5) == 0, "content");
    teardown();
    return true;
}

/* the owner may change the mode and the group, but not the owner */
static bool t_owner_can_change_mode_and_group(void)
{
    setup();
    create_secret(OWNER_UID, 50, 0600);
    fs->uid = OWNER_UID;
    /* else "/" itself can not be used */
    sqlite3_exec(fs->db, "UPDATE meta_data SET mode = mode | 511 WHERE key = '/'",
                 NULL, NULL, NULL);
    T_ASSERT_INT_EQ(sqlfs_proc_chmod(fs, "/secret", 0640), 0, "chmod");
    T_ASSERT_INT_EQ(sqlfs_proc_chown(fs, "/secret", OWNER_UID, 60), 0, "new group");
    T_ASSERT_INT_EQ(sqlfs_proc_chown(fs, "/secret", OTHER_UID, 60), -EACCES,
                    "new owner");
    fs->uid = 0;
    T_ASSERT_STR_EQ(get_rights(OTHER_UID, 60), "r--", "the new group can read");
    teardown();
    return true;
}

/* ============================================================
 *  Tests: special cases and internal functions
 * ============================================================ */

static bool t_statfs_fails(void)
{
    struct statvfs st;

    setup();
    start_faults(FAIL_STAT, 1, 1, 0);
    T_ASSERT_INT_EQ(sqlfs_proc_statfs(fs, "/", &st), -EIO, "statvfs fails");
    start_faults(FAIL_STAT, 2, 1, 0);
    T_ASSERT_INT_EQ(sqlfs_proc_statfs(fs, "/", &st), -EIO, "stat fails");
    teardown();
    return true;
}

static bool t_utime_without_time_uses_current_time(void)
{
    sqlfs_stat st;
    time_t before = time(NULL);

    setup();
    write_text("/file", "hello");
    sqlite3_exec(fs->db, "UPDATE meta_data SET mtime = 5", NULL, NULL, NULL);
    T_ASSERT_INT_EQ(sqlfs_proc_utime(fs, "/file", NULL), 0, "utime");
    T_ASSERT_INT_EQ(sqlfs_proc_getattr(fs, "/file", &st), 0, "getattr");
    T_ASSERT_TRUE(st.st_mtime >= before, "the current time");
    teardown();
    return true;
}

static bool t_readdir_can_be_stopped(void)
{
    setup();
    create_test_files();
    T_ASSERT_INT_EQ(sqlfs_proc_readdir(fs, "/dir", NULL, stop_at_first_entry, 0,
                                       NULL), 0, "readdir");
    T_ASSERT_TRUE(check_database(), "the database can still be used");
    teardown();
    return true;
}

static bool t_too_long_path_in_all_functions(void)
{
    static char path[PATH_MAX + 10];
    sqlfs_stat st;

    setup();
    memset(path, 'a', sizeof(path) - 1);
    path[0] = '/';
    T_ASSERT_INT_EQ(sqlfs_proc_getattr(fs, path, &st), -ENAMETOOLONG, "getattr");
    T_ASSERT_INT_EQ(sqlfs_proc_mkdir(fs, path, 0755), -ENAMETOOLONG, "mkdir");
    teardown();
    return true;
}

/* combinations of open flags that change less than they seem to */
static bool t_unusual_open_flags(void)
{
    struct fuse_file_info fi = { 0 };

    setup();
    create_test_files();
    fi.flags = O_RDWR | O_EXCL;
    T_ASSERT_INT_EQ(sqlfs_proc_open(fs, "/file", &fi), 0, "O_EXCL without O_CREAT");
    fi.flags = O_RDONLY | O_TRUNC;
    T_ASSERT_INT_EQ(sqlfs_proc_open(fs, "/file", &fi), 0, "O_TRUNC, but read only");
    T_ASSERT_INT_EQ(sqlfs_proc_read(fs, "/file", read_buffer, 30000, 0, NULL), 25000,
                    "the file was not truncated");
    fi.flags = O_RDONLY;
    T_ASSERT_INT_EQ(sqlfs_proc_open(fs, "/dir", &fi), 0, "directory, read only");

    /* the offset is ignored when appending, also a negative one */
    T_ASSERT_INT_EQ(sqlfs_proc_write(fs, "/file2", "xy", 2, -5, O_RDWR | O_APPEND),
                    2, "append with negative offset");
    T_ASSERT_INT_EQ(sqlfs_proc_read(fs, "/file2", read_buffer, 10, 0, NULL), 7, "size");
    T_ASSERT_TRUE(memcmp(read_buffer, "helloxy", 7) == 0, "content");

    T_ASSERT_INT_EQ(sqlfs_proc_mknod(fs, "/fifo", S_IFIFO | 0644, 0), 0, "fifo");
    teardown();
    return true;
}

static bool t_question_mark_and_slash_in_dir_name(void)
{
    setup();
    write_text("/what?/file", "1");
    write_text("/whats/file", "2");
    /* "/what?/" with a slash at the end is the same directory */
    T_ASSERT_INT_EQ(remove_key_subtree(fs, "/what?/"), 0, "delete");
    T_ASSERT_INT_EQ(sqlfs_proc_access(fs, "/what?/file", F_OK), -ENOENT, "deleted");
    T_ASSERT_INT_EQ(sqlfs_proc_access(fs, "/whats/file", F_OK), 0, "still there");
    teardown();
    return true;
}

static bool t_unusual_database_content(void)
{
    key_value value = { read_buffer, 100 };

    setup();
    create_test_files();
    T_ASSERT_INT_EQ(sqlfs_get_value(fs, "/file2", &value, 0, 100), 1, "read too much");
    T_ASSERT_TRUE(memcmp(read_buffer, "hello", 5) == 0, "content");

    sqlite3_exec(fs->db, "INSERT INTO meta_data (key) VALUES ('/no_type')",
                 NULL, NULL, NULL);
    T_ASSERT_INT_EQ(sqlfs_is_dir(fs, "/no_type"), 0, "without type is no directory");

    char *json = sqlfs_query_json(fs, "SELECT -9e999 AS x");
    T_ASSERT_STR_EQ(json, "[{\"x\":null}]", "JSON has no negative infinity");
    sqlfs_free_string(json);
    teardown();
    return true;
}

/* sqlfs_init() without a name keeps the last name */
static bool t_init_without_name_keeps_name(void)
{
    sqlfs_stat st;

    setup();
    write_text("/file", "hello");
    sqlfs_close(fs);
#ifdef HAVE_LIBSQLCIPHER
    sqlfs_init_password(NULL, PASSWORD);
#else
    sqlfs_init(NULL);
#endif
    /* NULL: sqlfs opens the database for this thread */
    T_ASSERT_INT_EQ(sqlfs_proc_getattr(NULL, "/file", &st), 0, "same database");
    T_ASSERT_INT_EQ(sqlfs_close_all(), 1, "close");
    delete_db();
    return true;
}

/* a database error in the middle of an update must give an error */
static bool t_table_is_read_only(void)
{
    setup();
    create_test_files();
    sqlite3_exec(fs->db, "CREATE TRIGGER no_update BEFORE UPDATE ON value_data "
                 "BEGIN SELECT raise(ABORT, 'read only'); END", NULL, NULL, NULL);
    sqlite3_exec(fs->db, "CREATE TRIGGER no_delete BEFORE DELETE ON meta_data "
                 "BEGIN SELECT raise(ABORT, 'read only'); END", NULL, NULL, NULL);
    T_ASSERT_TRUE(do_write_inside_file() < 0, "write");
    T_ASSERT_TRUE(do_truncate_longer() < 0, "truncate");
    T_ASSERT_TRUE(do_unlink() < 0, "unlink");
    T_ASSERT_TRUE(do_rmdir() < 0, "rmdir");
    T_ASSERT_TRUE(do_del_tree() < 0, "del_tree");
    T_ASSERT_TRUE(do_rename_file() < 0, "rename over a file");
    teardown();
    return true;
}

static bool t_internal_functions(void)
{
    char small_buffer[10];
    uid_t uid = 0;
    gid_t gid = 0;
    mode_t mode = 0;

    setup();
    create_secret(OWNER_UID, 50, 0640);

    T_ASSERT_PTR_NULL(make_str_copy(NULL), "copy of NULL");
    T_ASSERT_INT_EQ(get_current_free_pages(NULL), -1, "free pages of NULL");
    prepstmtcount(NULL);
    prepstmtcount(fs->db);

    T_ASSERT_INT_EQ(get_permission_data(fs, "/secret", &gid, &uid, &mode), 0, "1");
    T_ASSERT_INT_EQ(uid, OWNER_UID, "uid");
    T_ASSERT_INT_EQ(gid, 50, "gid");
    T_ASSERT_INT_EQ(mode & 0777, 0640, "mode");
    T_ASSERT_INT_EQ(get_parent_permission_data(fs, "/dir/one", &gid, &uid, &mode), 0, "2");
    T_ASSERT_INT_EQ(uid, 0, "uid of the directory");
    T_ASSERT_TRUE(S_ISDIR(mode), "the parent is a directory");
    T_ASSERT_INT_EQ(get_parent_permission_data(fs, "/", &gid, &uid, &mode),
                    SQLITE_NOTFOUND, "root has no parent");

    T_ASSERT_INT_EQ(key_shorten_value(fs, "/missing", 1), SQLITE_ERROR, "shorten");
    T_ASSERT_INT_EQ(key_set_type(fs, "/missing", TYPE_INT), SQLITE_ERROR, "type");

    /* "/" is not a child of itself, so it must not be renamed */
    sqlite3_exec(fs->db, "DELETE FROM meta_data WHERE key != '/'", NULL, NULL, NULL);
    T_ASSERT_INT_EQ(rename_dir_children(fs, "/", "/moved"), 0, "rename children");
    T_ASSERT_INT_EQ(sqlfs_is_dir(fs, "/"), 1, "root still exists");

    /* commit with break_transaction() */
    begin_transaction(fs);
    write_text("/file3", "hello");
    T_ASSERT_INT_EQ(break_transaction(fs, 1), SQLITE_OK, "commit");
    fs->transaction_level = 0;
    T_ASSERT_INT_EQ(sqlfs_proc_access(fs, "/file3", R_OK), 0, "was stored");

    sqlite3_str *json = sqlite3_str_new(NULL);
    append_json_string(json, NULL);
    char *text = sqlite3_str_finish(json);
    T_ASSERT_STR_EQ(text, "\"\"", "NULL is an empty JSON string");
    sqlite3_free(text);

#ifdef HAVE_LIBSQLCIPHER
    uint8_t key[REQUIRED_KEY_LENGTH] = { 0 };
    T_ASSERT_INT_EQ(generate_sqlcipher_raw_key(key, sizeof(key), small_buffer,
                    sizeof(small_buffer)), 0, "the buffer is too small");
    T_ASSERT_INT_EQ(generate_sqlcipher_raw_key(key, 5, read_buffer,
                    sizeof(read_buffer)), 0, "the key is too short");
    T_ASSERT_INT_EQ(sqlfs_rekey(DB, key, sizeof(key), key, sizeof(key)), 0,
                    "rekey is refused while the database is open");
#else
    (void)small_buffer;
#endif
    teardown();
    return true;
}

#ifdef HAVE_LIBSQLCIPHER
static bool t_change_password_fails(void)
{
    setup();
    write_text("/file", "hello");
    sqlfs_close(fs);

    start_faults(FAIL_KEY, 2, 1, SQLITE_IOERR);   /* 1: key, 2: rekey */
    int rc = sqlfs_change_password(DB, PASSWORD, "new password");
    stop_faults();
    sqlfs_close_all();
    T_ASSERT_INT_EQ(rc, 0, "change_password must fail");

    T_ASSERT_INT_EQ(open_db(), 1, "the old password still works");
    T_ASSERT_INT_EQ(sqlfs_proc_read(fs, "/file", read_buffer, 5, 0, NULL), 5, "read");
    teardown();
    return true;
}
#endif

/* ---- main ---- */

int main(void)
{
    printf(C_BOLD "\n   SQLFS  -  Fault Injection Tests\n\n" C_RESET);

    /* sqlfs prints a message for every error, these are thousands here */
    if (getenv("SHOW_ERRORS") == NULL)
    {
        if (freopen("/dev/null", "w", stderr) == NULL)
        {
            return 1;
        }
    }

    TEST_SUITE("every call to SQLite fails once");
    RUN_TEST(t_step_fails_with_io_error);
    RUN_TEST(t_step_fails_with_busy);
    RUN_TEST(t_step_is_busy_for_a_short_time);
    RUN_TEST(t_prepare_fails);
    RUN_TEST(t_bind_fails);
    RUN_TEST(t_all_following_calls_fail);
    SUITE_END();

    TEST_SUITE("all or nothing");
    RUN_TEST(t_all_or_nothing_with_io_error);
    RUN_TEST(t_all_or_nothing_with_full_disk);
    RUN_TEST(t_all_or_nothing_with_busy);
    RUN_TEST(t_all_or_nothing_when_prepare_fails);
    RUN_TEST(t_no_transaction_is_left_open);
    RUN_TEST(t_transaction_was_ended_by_sqlite);
    SUITE_END();

    TEST_SUITE("open and close");
    RUN_TEST(t_open_fails);
    RUN_TEST(t_open_without_file_name);
    RUN_TEST(t_no_instance_for_this_thread);
    RUN_TEST(t_operations_when_database_can_not_be_opened);
    RUN_TEST(t_close_is_busy);
    RUN_TEST(t_finalize_twice_is_safe);
    SUITE_END();

    TEST_SUITE("permissions");
    RUN_TEST(t_permissions_for_all_modes);
    RUN_TEST(t_permissions_of_additional_group);
    RUN_TEST(t_operations_without_permission);
    RUN_TEST(t_owner_can_change_mode_and_group);
    SUITE_END();

    TEST_SUITE("special cases");
    RUN_TEST(t_statfs_fails);
    RUN_TEST(t_utime_without_time_uses_current_time);
    RUN_TEST(t_readdir_can_be_stopped);
    RUN_TEST(t_too_long_path_in_all_functions);
    RUN_TEST(t_unusual_open_flags);
    RUN_TEST(t_question_mark_and_slash_in_dir_name);
    RUN_TEST(t_unusual_database_content);
    RUN_TEST(t_init_without_name_keeps_name);
    RUN_TEST(t_table_is_read_only);
    RUN_TEST(t_internal_functions);
#ifdef HAVE_LIBSQLCIPHER
    RUN_TEST(t_change_password_fails);
#endif
    SUITE_END();

    return test_summary("Fault Injection");
}
