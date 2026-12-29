/*
 * test_errors.c - broken databases and SQL errors.
 *
 * When something is wrong with the database, every function must return an
 * error. It must not crash and it must not report success.
 */
#include <fcntl.h>
#include <unistd.h>
#include "test_framework.h"
#include "../sqlfs.h"

#define DB "_test_errors.db"

static sqlfs_t *fs;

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
    sqlfs_open(DB, &fs);
    sqlfs_proc_mkdir(fs, "/dir", 0755);
    sqlfs_proc_write(fs, "/file", "hello", 5, 0, O_RDWR | O_CREAT);
}

static void teardown(void)
{
    sqlfs_close(fs);
    delete_db();
}

/* ---- tests: a table is missing ---- */

/* call every function, all of them must fail */
static bool check_all_functions_fail(void)
{
    char buffer[16];
    sqlfs_stat st;
    struct fuse_file_info fi = { 0 };
    struct utimbuf times = { 1, 1 };
    key_attr attr;
    int count = 0;

    memset(&attr, 0, sizeof(attr));
    T_ASSERT_TRUE(sqlfs_proc_getattr(fs, "/file", &st) < 0, "getattr");
    T_ASSERT_TRUE(sqlfs_proc_access(fs, "/file", F_OK) < 0, "access");
    T_ASSERT_TRUE(sqlfs_proc_read(fs, "/file", buffer, 5, 0, NULL) < 0, "read");
    T_ASSERT_TRUE(sqlfs_proc_write(fs, "/file", "x", 1, 0, O_RDWR) < 0, "write");
    T_ASSERT_TRUE(sqlfs_proc_truncate(fs, "/file", 1) < 0, "truncate");
    T_ASSERT_TRUE(sqlfs_proc_mkdir(fs, "/new", 0755) < 0, "mkdir");
    T_ASSERT_TRUE(sqlfs_proc_mknod(fs, "/new", S_IFREG, 0) < 0, "mknod");
    T_ASSERT_TRUE(sqlfs_proc_create(fs, "/new", 0644, &fi) < 0, "create");
    T_ASSERT_TRUE(sqlfs_proc_open(fs, "/file", &fi) < 0, "open");
    T_ASSERT_TRUE(sqlfs_proc_unlink(fs, "/file") < 0, "unlink");
    T_ASSERT_TRUE(sqlfs_proc_rmdir(fs, "/dir") < 0, "rmdir");
    T_ASSERT_TRUE(sqlfs_proc_rename(fs, "/file", "/new") < 0, "rename");
    T_ASSERT_TRUE(sqlfs_proc_symlink(fs, "/file", "/new") < 0, "symlink");
    T_ASSERT_TRUE(sqlfs_proc_readlink(fs, "/file", buffer, 5) < 0, "readlink");
    T_ASSERT_TRUE(sqlfs_proc_chmod(fs, "/file", 0644) < 0, "chmod");
    T_ASSERT_TRUE(sqlfs_proc_chown(fs, "/file", 1, 1) < 0, "chown");
    T_ASSERT_TRUE(sqlfs_proc_utime(fs, "/file", &times) < 0, "utime");
    T_ASSERT_TRUE(sqlfs_proc_readdir(fs, "/", &count, NULL, 0, NULL) < 0, "readdir");
    T_ASSERT_TRUE(sqlfs_del_tree(fs, "/dir") < 0, "del_tree");
    T_ASSERT_TRUE(sqlfs_get_attr(fs, "/file", &attr) < 0, "get_attr");
    T_ASSERT_TRUE(sqlfs_list_keys(fs, "*", &count, NULL) < 0, "list_keys");
    return true;
}

static bool t_missing_meta_table(void)
{
    setup();
    T_ASSERT_INT_EQ(sqlfs_exec_sql(fs, "DROP TABLE meta_data", NULL), 0, "drop");
    T_ASSERT_TRUE(check_all_functions_fail(), "all functions return an error");
    teardown();
    return true;
}

static bool t_missing_value_table(void)
{
    char buffer[16];

    setup();
    T_ASSERT_INT_EQ(sqlfs_exec_sql(fs, "DROP TABLE value_data", NULL), 0, "drop");
    T_ASSERT_TRUE(sqlfs_proc_read(fs, "/file", buffer, 5, 0, NULL) < 0, "read");
    T_ASSERT_TRUE(sqlfs_proc_write(fs, "/file", "x", 1, 0, O_RDWR) < 0, "write");
    teardown();
    return true;
}

/* ---- tests: the database file is broken ---- */

static bool t_open_file_that_is_no_database(void)
{
    sqlfs_t *broken = NULL;

    delete_db();
    FILE *file = fopen(DB, "wb");
    T_ASSERT_PTR_NOT_NULL(file, "create file");
    for (int i = 0; i < 20000; i++)
    {
        fputc('x', file);
    }
    fclose(file);

    T_ASSERT_INT_EQ(sqlfs_open(DB, &broken), 0, "open must fail");
    T_ASSERT_PTR_NULL(broken, "no instance is returned");
    T_ASSERT_INT_EQ(sqlfs_instance_count(), 0, "nothing is open");
    delete_db();
    return true;
}

static bool t_open_empty_file(void)
{
    delete_db();
    FILE *file = fopen(DB, "wb");
    T_ASSERT_PTR_NOT_NULL(file, "create file");
    fclose(file);

    T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "an empty file is a new database");
    T_ASSERT_INT_EQ(sqlfs_proc_mkdir(fs, "/dir", 0755), 0, "it can be used");
    teardown();
    return true;
}

/* overwrite the database at many places: errors are fine, a crash is not */
static bool t_damaged_database_does_not_crash(void)
{
    static char data[20000];

    for (long position = 200; position < 60000; position = position + 3001)
    {
        delete_db();
        sqlfs_open(DB, &fs);
        sqlfs_proc_write(fs, "/file", data, sizeof(data), 0, O_RDWR | O_CREAT);
        sqlfs_close(fs);

        FILE *file = fopen(DB, "r+b");
        T_ASSERT_PTR_NOT_NULL(file, "open the raw file");
        fseek(file, position, SEEK_SET);
        for (int i = 0; i < 64; i++)
        {
            fputc(0xFF, file);
        }
        fclose(file);

        if (sqlfs_open(DB, &fs) == 1)
        {
            sqlfs_proc_read(fs, "/file", data, sizeof(data), 0, NULL);
            sqlfs_proc_write(fs, "/file", "x", 1, 9000, O_RDWR);
            sqlfs_proc_mkdir(fs, "/dir", 0755);
            sqlfs_proc_unlink(fs, "/file");
            sqlfs_close(fs);
        }
        memset(data, 0, sizeof(data));
    }
    delete_db();
    return true;
}

/* ---- tests: raw SQL ---- */

static bool t_compact_works_after_sql_errors(void)
{
    char *error = NULL;

    setup();
    T_ASSERT_INT_NE(sqlfs_exec_sql(fs, "SELECT * FROM missing", &error), 0, "exec");
    T_ASSERT_PTR_NOT_NULL(error, "there is an error message");
    sqlfs_free_string(error);
    T_ASSERT_PTR_NULL(sqlfs_query_json(fs, "SELECT abs(-9223372036854775808)"),
                      "an error while the query is running");
    T_ASSERT_INT_EQ(sqlfs_compact(fs), 0, "compact still works");
    teardown();
    return true;
}

static bool t_query_json_control_characters(void)
{
    setup();
    char *json = sqlfs_query_json(fs, "SELECT char(9, 10, 13, 1, 92, 34) AS x");
    T_ASSERT_STR_EQ(json, "[{\"x\":\"\\t\\n\\r\\u0001\\\\\\\"\"}]", "escaped");
    sqlfs_free_string(json);
    teardown();
    return true;
}

/* ---- main ---- */

int main(void)
{
    printf(C_BOLD "\n   SQLFS  -  Error Tests\n\n" C_RESET);

    TEST_SUITE("missing table");
    RUN_TEST(t_missing_meta_table);
    RUN_TEST(t_missing_value_table);
    SUITE_END();

    TEST_SUITE("broken database file");
    RUN_TEST(t_open_file_that_is_no_database);
    RUN_TEST(t_open_empty_file);
    RUN_TEST(t_damaged_database_does_not_crash);
    SUITE_END();

    TEST_SUITE("raw SQL");
    RUN_TEST(t_compact_works_after_sql_errors);
    RUN_TEST(t_query_json_control_characters);
    SUITE_END();

    return test_summary("Errors");
}
