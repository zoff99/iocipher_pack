/*
 * test_raw_sql.c — sqlfs_exec_sql / sqlfs_query_json / sqlfs_free_string
 *
 * These tests run against plain SQLite (the default unit_test build)
 * and against SQLCipher builds alike: the raw-SQL API does not depend
 * on the codec.
 */
#include <unistd.h>
#include <fcntl.h>
#include <locale.h>
#include "test_framework.h"
#include "../sqlfs.h"

#define DB "_test_raw_sql.db"
static sqlfs_t *fs;

static void setup(void) {
    unlink(DB); unlink(DB "-wal"); unlink(DB "-shm"); unlink(DB "-journal");
    sqlfs_open(DB, &fs);
}
static void teardown(void) {
    sqlfs_close(fs);
    unlink(DB); unlink(DB "-wal"); unlink(DB "-shm"); unlink(DB "-journal");
}

/* ── tests ────────────────────────────────────────────────────── */

static bool t_exec_create_insert_select(void) {
    setup();
    int rc = sqlfs_exec_sql(fs,
        "CREATE TABLE notes(id INTEGER PRIMARY KEY, note TEXT)", NULL);
    T_ASSERT_INT_EQ(rc, 0, "CREATE TABLE returns SQLITE_OK");

    rc = sqlfs_exec_sql(fs, "INSERT INTO notes(note) VALUES('hello')", NULL);
    T_ASSERT_INT_EQ(rc, 0, "INSERT returns SQLITE_OK");

    char *json = sqlfs_query_json(fs, "SELECT id, note FROM notes");
    T_ASSERT_PTR_NOT_NULL(json, "query returns a result");
    T_ASSERT_STR_EQ(json, "[{\"id\":1,\"note\":\"hello\"}]", "JSON rows match");
    sqlfs_free_string(json);
    teardown();
    return true;
}

static bool t_query_empty_result(void) {
    setup();
    sqlfs_exec_sql(fs, "CREATE TABLE t(x)", NULL);
    char *json = sqlfs_query_json(fs, "SELECT x FROM t");
    T_ASSERT_STR_EQ(json, "[]", "no rows -> empty JSON array");
    sqlfs_free_string(json);
    teardown();
    return true;
}

static bool t_query_types_and_null(void) {
    setup();
    char *json = sqlfs_query_json(fs,
        "SELECT NULL AS a, 7 AS b, 2.5 AS c, 'txt' AS d, x'0102' AS e");
    T_ASSERT_PTR_NOT_NULL(json, "query ok");
    T_ASSERT_STR_EQ(json,
        "[{\"a\":null,\"b\":7,\"c\":2.500000,\"d\":\"txt\",\"e\":\"<blob 2 bytes>\"}]",
        "NULL / int / float / text / blob rendered correctly");
    sqlfs_free_string(json);
    teardown();
    return true;
}

static bool t_query_string_escaping(void) {
    setup();
    /* The value contains a double quote and a backslash.
     * SQL literal: 'a"b\c'   ->   JSON must render: "a\"b\\c" */
    char *json = sqlfs_query_json(fs, "SELECT 'a\"b\\c' AS s");
    T_ASSERT_PTR_NOT_NULL(json, "query ok");
    T_ASSERT_STR_EQ(json, "[{\"s\":\"a\\\"b\\\\c\"}]", "quote and backslash escaped");
    sqlfs_free_string(json);
    teardown();
    return true;
}

static bool t_query_sees_vfs_files(void) {
    setup();
    sqlfs_proc_write(fs, "/raw_sql_file.txt", "hello", 5, 0,
                     O_RDWR | O_CREAT | O_TRUNC);
    char *json = sqlfs_query_json(fs,
        "SELECT count(*) AS n, sum(size) AS bytes FROM meta_data "
        "WHERE key='/raw_sql_file.txt'");
    T_ASSERT_STR_EQ(json, "[{\"n\":1,\"bytes\":5}]", "SQL sees the VFS file");
    sqlfs_free_string(json);
    teardown();
    return true;
}

static bool t_bad_sql_reports_error(void) {
    setup();
    char *err = NULL;
    int rc = sqlfs_exec_sql(fs, "THIS IS NOT SQL", &err);
    T_ASSERT_INT_NE(rc, 0, "bad SQL returns an error code");
    T_ASSERT_PTR_NOT_NULL(err, "error message is set");
    sqlfs_free_string(err);

    char *json = sqlfs_query_json(fs, "THIS IS NOT SQL");
    T_ASSERT_PTR_NULL(json, "bad query returns NULL");
    teardown();
    return true;
}

static bool t_exec_joins_open_transaction(void) {
    setup();
    sqlfs_exec_sql(fs, "CREATE TABLE t(x)", NULL);

    sqlfs_begin_transaction(fs);
    sqlfs_exec_sql(fs, "INSERT INTO t VALUES(1)", NULL);
    char *json = sqlfs_query_json(fs, "SELECT count(*) AS n FROM t");
    T_ASSERT_STR_EQ(json, "[{\"n\":1}]", "insert visible inside transaction");
    sqlfs_free_string(json);

    sqlfs_break_transaction(fs);   /* rollback */
    json = sqlfs_query_json(fs, "SELECT count(*) AS n FROM t");
    T_ASSERT_STR_EQ(json, "[{\"n\":0}]", "rollback removed the insert");
    sqlfs_free_string(json);
    teardown();
    return true;
}

static bool t_many_rows_and_limit(void) {
    setup();
    sqlfs_exec_sql(fs, "CREATE TABLE t(i INTEGER)", NULL);
    for (int i = 0; i < 100; i++) {
        char sql[64];
        snprintf(sql, sizeof(sql), "INSERT INTO t VALUES(%d)", i);
        sqlfs_exec_sql(fs, sql, NULL);
    }
    char *json = sqlfs_query_json(fs, "SELECT count(*) AS n FROM t");
    T_ASSERT_STR_EQ(json, "[{\"n\":100}]", "100 rows inserted");
    sqlfs_free_string(json);

    json = sqlfs_query_json(fs, "SELECT i FROM t ORDER BY i LIMIT 2");
    T_ASSERT_STR_EQ(json, "[{\"i\":0},{\"i\":1}]", "LIMIT works");
    sqlfs_free_string(json);
    teardown();
    return true;
}

static bool t_free_string_null_is_safe(void) {
    sqlfs_free_string(NULL);   /* must be a no-op, not a crash */
    T_ASSERT_TRUE(true, "sqlfs_free_string(NULL) survived");
    return true;
}

/* a German locale uses a comma in numbers, but JSON always needs a point */
static bool t_query_numbers_with_german_locale(void) {
    if (setlocale(LC_NUMERIC, "de_AT.UTF-8") == NULL
            && setlocale(LC_NUMERIC, "de_DE.UTF-8") == NULL) {
        printf("    skipped, no German locale is installed\n");
        return true;
    }
    setup();
    char *json = sqlfs_query_json(fs, "SELECT 2.5 AS a, 0.0000001 AS b");
    setlocale(LC_NUMERIC, "C");
    T_ASSERT_STR_EQ(json, "[{\"a\":2.500000,\"b\":1.0e-07}]", "same JSON as without a locale");
    sqlfs_free_string(json);
    teardown();
    return true;
}

/* ── main ─────────────────────────────────────────────────────── */
int main(void)
{
    printf(C_BOLD "\n");
    printf("  ════════════════════════════════════════════════════════════\n");
    printf("   SQLFS  ·  Raw SQL Tests\n");
    printf("  ════════════════════════════════════════════════════════════\n");
    printf(C_RESET "\n");

    TEST_SUITE("execSQL / queryJSON basics");
    RUN_TEST(t_exec_create_insert_select);
    RUN_TEST(t_query_empty_result);
    RUN_TEST(t_query_types_and_null);
    RUN_TEST(t_query_string_escaping);
    RUN_TEST(t_query_numbers_with_german_locale);
    RUN_TEST(t_many_rows_and_limit);
    SUITE_END();

    TEST_SUITE("VFS integration / errors / transactions");
    RUN_TEST(t_query_sees_vfs_files);
    RUN_TEST(t_bad_sql_reports_error);
    RUN_TEST(t_exec_joins_open_transaction);
    RUN_TEST(t_free_string_null_is_safe);
    SUITE_END();

    return test_summary("Raw SQL");
}
