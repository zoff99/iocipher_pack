/*
 * test_sqlcipher_rekey.c - change the password or key of a database.
 *
 * If something goes wrong here, the user can never open the data again.
 */
#include <fcntl.h>
#include <stdint.h>
#include <unistd.h>
#include "test_framework.h"
#include "sqlfs.h"

#define DB "_test_sqlcipher_rekey.db"
#define OLD_PASSWORD "old password"
#define NEW_PASSWORD "new p\xc3\xa4ssword"
#define KEY_SIZE 32

#define TEST_FILE "/file.bin"
#define TEST_FILE_SIZE 100000   /* many database pages must be changed */

static char file_data[TEST_FILE_SIZE];
static char read_buffer[TEST_FILE_SIZE];

/* ---- small helpers ---- */

static void delete_db(void)
{
    unlink(DB);
    unlink(DB "-wal");
    unlink(DB "-shm");
    unlink(DB "-journal");
}

/* write the test file and close the database */
static bool write_and_close(sqlfs_t *fs)
{
    for (int i = 0; i < TEST_FILE_SIZE; i++)
    {
        file_data[i] = (char)(i * 7);
    }
    int written = sqlfs_proc_write(fs, TEST_FILE, file_data, TEST_FILE_SIZE, 0,
                                   O_RDWR | O_CREAT);
    sqlfs_close(fs);
    return written == TEST_FILE_SIZE;
}

/* compare the test file and close the database */
static bool check_and_close(sqlfs_t *fs)
{
    int bytes = sqlfs_proc_read(fs, TEST_FILE, read_buffer, TEST_FILE_SIZE, 0, NULL);
    sqlfs_close(fs);
    if (bytes != TEST_FILE_SIZE)
    {
        return false;
    }
    return memcmp(read_buffer, file_data, TEST_FILE_SIZE) == 0;
}

/* create a new database with OLD_PASSWORD and the test file */
static bool create_db(void)
{
    sqlfs_t *fs = NULL;

    delete_db();
    if (sqlfs_open_password(DB, OLD_PASSWORD, &fs) != 1)
    {
        return false;
    }
    return write_and_close(fs);
}

/* returns true if the password opens the database and the file is correct */
static bool password_works(const char *password)
{
    sqlfs_t *fs = NULL;

    if (sqlfs_open_password(DB, password, &fs) != 1)
    {
        return false;
    }
    return check_and_close(fs);
}

static void make_key(uint8_t *key, int first_byte)
{
    for (int i = 0; i < KEY_SIZE; i++)
    {
        key[i] = (uint8_t)(first_byte + i);
    }
}

/* ---- tests: password ---- */

static bool t_change_password(void)
{
    T_ASSERT_TRUE(create_db(), "create");
    T_ASSERT_INT_EQ(sqlfs_change_password(DB, OLD_PASSWORD, NEW_PASSWORD), 1,
                    "change the password");
    T_ASSERT_INT_EQ(sqlfs_instance_count(), 0, "nothing is open");
    T_ASSERT_FALSE(password_works(OLD_PASSWORD), "old password is refused");
    T_ASSERT_TRUE(password_works(NEW_PASSWORD), "new password works");
    delete_db();
    return true;
}

static bool t_change_password_with_wrong_old_password(void)
{
    T_ASSERT_TRUE(create_db(), "create");
    T_ASSERT_INT_EQ(sqlfs_change_password(DB, "wrong", NEW_PASSWORD), 0,
                    "the old password is wrong");
    T_ASSERT_FALSE(password_works(NEW_PASSWORD), "new password is refused");
    T_ASSERT_TRUE(password_works(OLD_PASSWORD), "old password still works");
    delete_db();
    return true;
}

static bool t_change_password_while_open_is_refused(void)
{
    sqlfs_t *fs = NULL;

    T_ASSERT_TRUE(create_db(), "create");
    T_ASSERT_INT_EQ(sqlfs_open_password(DB, OLD_PASSWORD, &fs), 1, "open");
    T_ASSERT_INT_EQ(sqlfs_change_password(DB, OLD_PASSWORD, NEW_PASSWORD), 0,
                    "the database is in use");
    T_ASSERT_TRUE(check_and_close(fs), "the open database still works");
    T_ASSERT_TRUE(password_works(OLD_PASSWORD), "old password still works");
    delete_db();
    return true;
}

/* upper and lower case, spaces and similar passwords are all different */
static bool t_similar_passwords_are_refused(void)
{
    const char *similar[] = { "Old password", "old password ", " old password",
                              "old passwor", "old password1", "oldpassword" };

    T_ASSERT_TRUE(create_db(), "create");
    for (int i = 0; i < 6; i++)
    {
        T_ASSERT_FALSE(password_works(similar[i]), similar[i]);
    }
    T_ASSERT_TRUE(password_works(OLD_PASSWORD), "correct password works");
    delete_db();
    return true;
}

/* quotes must not end the password too early or run as SQL */
static bool t_password_with_special_characters(void)
{
    const char *password = "'; DROP TABLE meta_data; --\"\\%s\n";

    T_ASSERT_TRUE(create_db(), "create");
    T_ASSERT_INT_EQ(sqlfs_change_password(DB, OLD_PASSWORD, password), 1, "change");
    T_ASSERT_FALSE(password_works("'"), "a part of the password is refused");
    T_ASSERT_TRUE(password_works(password), "the whole password works");
    delete_db();
    return true;
}

static bool t_too_long_new_password_is_refused(void)
{
    char password[MAX_PASSWORD_LENGTH + 2];

    memset(password, 'p', sizeof(password));
    password[sizeof(password) - 1] = '\0';
    T_ASSERT_TRUE(create_db(), "create");
    T_ASSERT_INT_EQ(sqlfs_change_password(DB, OLD_PASSWORD, password), 0,
                    "the new password is too long");
    T_ASSERT_TRUE(password_works(OLD_PASSWORD), "old password still works");
    delete_db();
    return true;
}

/* ---- tests: raw key ---- */

static bool t_rekey(void)
{
    uint8_t old_key[KEY_SIZE];
    uint8_t new_key[KEY_SIZE];
    sqlfs_t *fs = NULL;

    make_key(old_key, 1);
    make_key(new_key, 200);   /* also tests bytes larger than 127 */
    delete_db();
    T_ASSERT_INT_EQ(sqlfs_open_key(DB, old_key, KEY_SIZE, &fs), 1, "create");
    T_ASSERT_TRUE(write_and_close(fs), "write");

    T_ASSERT_INT_EQ(sqlfs_rekey(DB, old_key, KEY_SIZE, new_key, KEY_SIZE), 1, "rekey");
    T_ASSERT_INT_EQ(sqlfs_open_key(DB, old_key, KEY_SIZE, &fs), 0, "old key");
    T_ASSERT_INT_EQ(sqlfs_open_key(DB, new_key, KEY_SIZE, &fs), 1, "new key");
    T_ASSERT_TRUE(check_and_close(fs), "file is correct");
    delete_db();
    return true;
}

static bool t_rekey_with_wrong_length_is_refused(void)
{
    uint8_t old_key[KEY_SIZE];
    uint8_t new_key[KEY_SIZE];
    sqlfs_t *fs = NULL;

    make_key(old_key, 1);
    make_key(new_key, 2);
    delete_db();
    T_ASSERT_INT_EQ(sqlfs_open_key(DB, old_key, KEY_SIZE, &fs), 1, "create");
    T_ASSERT_TRUE(write_and_close(fs), "write");

    T_ASSERT_INT_EQ(sqlfs_rekey(DB, old_key, 31, new_key, KEY_SIZE), 0, "old key");
    T_ASSERT_INT_EQ(sqlfs_rekey(DB, old_key, KEY_SIZE, new_key, 16), 0, "new key");
    T_ASSERT_INT_EQ(sqlfs_open_key(DB, old_key, KEY_SIZE, &fs), 1, "old key works");
    T_ASSERT_TRUE(check_and_close(fs), "file is correct");
    delete_db();
    return true;
}

/* ---- main ---- */

int main(void)
{
    printf(C_BOLD "\n   SQLFS  -  SQLCipher Rekey Tests\n\n" C_RESET);

    TEST_SUITE("password");
    RUN_TEST(t_change_password);
    RUN_TEST(t_change_password_with_wrong_old_password);
    RUN_TEST(t_change_password_while_open_is_refused);
    RUN_TEST(t_similar_passwords_are_refused);
    RUN_TEST(t_password_with_special_characters);
    RUN_TEST(t_too_long_new_password_is_refused);
    SUITE_END();

    TEST_SUITE("raw key");
    RUN_TEST(t_rekey);
    RUN_TEST(t_rekey_with_wrong_length_is_refused);
    SUITE_END();

    return test_summary("SQLCipher Rekey");
}
