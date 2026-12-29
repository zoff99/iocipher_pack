/*
 * test_sqlcipher.c - encryption tests for sqlfs with SQLCipher.
 *
 * The tests in ../unit_test/ never look at the encryption itself.
 * These tests check that the database file is really encrypted, that a
 * wrong password or key is refused, and that damaged data is detected.
 */
#include <fcntl.h>
#include <stdint.h>
#include <unistd.h>
#include "test_framework.h"
#include "sqlfs.h"

#define DB "_test_sqlcipher.db"
#define GOOD_PASSWORD "correct horse"
#define WRONG_PASSWORD "wrong horse"

#define KEY_SIZE 32
#define TEST_FILE "/secret.txt"
#define TEST_TEXT "PLAINTEXT-MARKER-0123456789"
#define TEST_TEXT_LEN ((int)sizeof(TEST_TEXT) - 1)

/* ---- small helpers ---- */

static void delete_db(void)
{
    unlink(DB);
    unlink(DB "-wal");
    unlink(DB "-shm");
    unlink(DB "-journal");
}

/* write TEST_TEXT into TEST_FILE, returns true on success */
static bool write_test_file(sqlfs_t *fs)
{
    int written = sqlfs_proc_write(fs, TEST_FILE, TEST_TEXT, TEST_TEXT_LEN,
                                   0, O_RDWR | O_CREAT);
    return written == TEST_TEXT_LEN;
}

/* read TEST_FILE and compare it to TEST_TEXT, returns true if equal */
static bool check_test_file(sqlfs_t *fs)
{
    char buffer[TEST_TEXT_LEN + 1];
    memset(buffer, 0, sizeof(buffer));

    int bytes = sqlfs_proc_read(fs, TEST_FILE, buffer, TEST_TEXT_LEN, 0, NULL);
    if (bytes != TEST_TEXT_LEN)
    {
        return false;
    }
    return strcmp(buffer, TEST_TEXT) == 0;
}

/* create a new encrypted database that contains TEST_FILE */
static bool create_db_with_password(void)
{
    sqlfs_t *fs = NULL;

    delete_db();
    if (sqlfs_open_password(DB, GOOD_PASSWORD, &fs) != 1)
    {
        return false;
    }

    bool ok = write_test_file(fs);
    sqlfs_close(fs);
    return ok;
}

/* returns true if the raw database file contains the given bytes */
static bool db_file_contains(const char *needle, size_t needle_len)
{
    bool found = false;
    FILE *file = fopen(DB, "rb");
    if (file == NULL)
    {
        return false;
    }

    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);

    char *data = NULL;
    if (size > 0)
    {
        data = malloc((size_t)size);
    }

    if (data != NULL && fread(data, 1, (size_t)size, file) == (size_t)size)
    {
        found = memmem(data, (size_t)size, needle, needle_len) != NULL;
    }

    free(data);
    fclose(file);
    return found;
}

/* ---- tests: password ---- */

static bool t_password_reopen_keeps_data(void)
{
    sqlfs_t *fs = NULL;

    T_ASSERT_TRUE(create_db_with_password(), "create encrypted db");
    T_ASSERT_INT_EQ(sqlfs_open_password(DB, GOOD_PASSWORD, &fs), 1, "reopen");
    T_ASSERT_TRUE(check_test_file(fs), "content is the same after reopen");

    sqlfs_close(fs);
    delete_db();
    return true;
}

static bool t_wrong_password_is_refused(void)
{
    sqlfs_t *fs = NULL;

    T_ASSERT_TRUE(create_db_with_password(), "create encrypted db");
    T_ASSERT_INT_EQ(sqlfs_open_password(DB, WRONG_PASSWORD, &fs), 0,
                    "open with the wrong password must fail");

    /* the failed attempt must not damage the database */
    fs = NULL;
    T_ASSERT_INT_EQ(sqlfs_open_password(DB, GOOD_PASSWORD, &fs), 1,
                    "the correct password still works");
    T_ASSERT_TRUE(check_test_file(fs), "content is still intact");

    sqlfs_close(fs);
    delete_db();
    return true;
}

static bool t_open_without_password_is_refused(void)
{
    sqlfs_t *fs = NULL;

    T_ASSERT_TRUE(create_db_with_password(), "create encrypted db");
    T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 0, "open without password must fail");

    delete_db();
    return true;
}

/* ---- tests: raw key ---- */

static bool t_raw_key_reopen_and_wrong_key(void)
{
    uint8_t key[KEY_SIZE];
    sqlfs_t *fs = NULL;

    for (int i = 0; i < KEY_SIZE; i++)
    {
        key[i] = (uint8_t)(i + 1);
    }

    delete_db();
    T_ASSERT_INT_EQ(sqlfs_open_key(DB, key, KEY_SIZE, &fs), 1, "create");
    T_ASSERT_TRUE(write_test_file(fs), "write file");
    sqlfs_close(fs);

    fs = NULL;
    T_ASSERT_INT_EQ(sqlfs_open_key(DB, key, KEY_SIZE, &fs), 1, "reopen");
    T_ASSERT_TRUE(check_test_file(fs), "content is the same after reopen");
    sqlfs_close(fs);

    /* change one single bit of the key */
    key[0] = key[0] ^ 1;
    fs = NULL;
    T_ASSERT_INT_EQ(sqlfs_open_key(DB, key, KEY_SIZE, &fs), 0,
                    "open with the wrong key must fail");

    delete_db();
    return true;
}

/* ---- tests: database file ---- */

static bool t_db_file_is_encrypted(void)
{
    T_ASSERT_TRUE(create_db_with_password(), "create encrypted db");
    T_ASSERT_FALSE(db_file_contains("SQLite format 3", 15),
                   "no SQLite header in the file");
    T_ASSERT_FALSE(db_file_contains(TEST_TEXT, TEST_TEXT_LEN),
                   "no file content in the file");

    delete_db();
    return true;
}

/* Proves that db_file_contains() works: without a password the same
 * strings must be found, else the test above would always pass. */
static bool t_db_file_without_password_is_readable(void)
{
    sqlfs_t *fs = NULL;

    delete_db();
    T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "create plain db");
    T_ASSERT_TRUE(write_test_file(fs), "write file");
    sqlfs_close(fs);

    T_ASSERT_TRUE(db_file_contains("SQLite format 3", 15), "header is found");
    T_ASSERT_TRUE(db_file_contains(TEST_TEXT, TEST_TEXT_LEN), "text is found");

    delete_db();
    return true;
}

static bool t_damaged_page_is_detected(void)
{
    sqlfs_t *fs = NULL;

    T_ASSERT_TRUE(create_db_with_password(), "create encrypted db");

    /* flip all bits of one byte in the first page (after the 16 byte salt) */
    FILE *file = fopen(DB, "r+b");
    T_ASSERT_PTR_NOT_NULL(file, "open raw db file");
    fseek(file, 100, SEEK_SET);
    int old_byte = fgetc(file);
    fseek(file, 100, SEEK_SET);
    fputc(old_byte ^ 0xFF, file);
    fclose(file);

    T_ASSERT_INT_EQ(sqlfs_open_password(DB, GOOD_PASSWORD, &fs), 0,
                    "a damaged database must not open");

    delete_db();
    return true;
}

/* ---- main ---- */

int main(void)
{
    printf(C_BOLD "\n   SQLFS  -  SQLCipher Tests\n\n" C_RESET);

    TEST_SUITE("password");
    RUN_TEST(t_password_reopen_keeps_data);
    RUN_TEST(t_wrong_password_is_refused);
    RUN_TEST(t_open_without_password_is_refused);
    SUITE_END();

    TEST_SUITE("raw key");
    RUN_TEST(t_raw_key_reopen_and_wrong_key);
    SUITE_END();

    TEST_SUITE("database file");
    RUN_TEST(t_db_file_is_encrypted);
    RUN_TEST(t_db_file_without_password_is_readable);
    RUN_TEST(t_damaged_page_is_detected);
    SUITE_END();

    return test_summary("SQLCipher");
}
