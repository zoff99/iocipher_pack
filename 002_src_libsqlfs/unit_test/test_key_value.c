/*
 * test_key_value.c - the functions of sqlfs that work on keys and values.
 *
 * A key is the same as a path. These functions are used directly by an
 * application, not by the file functions of IOCipher.
 */
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include "test_framework.h"
#include "../sqlfs.h"

#define DB "_test_key_value.db"

static sqlfs_t *fs;

static void setup(void)
{
    unlink(DB);
    unlink(DB "-wal");
    unlink(DB "-shm");
    unlink(DB "-journal");
    sqlfs_open(DB, &fs);
}

static void teardown(void)
{
    sqlfs_close(fs);
    unlink(DB);
    unlink(DB "-wal");
    unlink(DB "-shm");
    unlink(DB "-journal");
}

static void write_text(const char *path, const char *text)
{
    sqlfs_proc_write(fs, path, text, strlen(text), 0, O_RDWR | O_CREAT);
}

static bool path_exists(const char *path)
{
    return sqlfs_proc_access(fs, path, F_OK) == 0;
}

static int count_entry(void *buf, const char *name, const struct stat *st,
                       off_t off)
{
    int *count = (int *)buf;
    *count = *count + 1;
    return 0;
}

/* returns 1, this means "stop here" */
static int stop_after_first_entry(void *buf, const char *name,
                                  const struct stat *st, off_t off)
{
    count_entry(buf, name, st, off);
    return 1;
}

/* ---- tests: values ---- */

static bool t_set_and_get_value(void)
{
    char buffer[16];
    key_value value;

    setup();
    write_text("/key", "");
    value.data = "0123456789";
    value.size = 10;
    T_ASSERT_INT_EQ(sqlfs_set_value(fs, "/key", &value, 0, 10), 1, "set");

    memset(buffer, 0, sizeof(buffer));
    value.data = buffer;
    value.size = 4;
    T_ASSERT_INT_EQ(sqlfs_get_value(fs, "/key", &value, 3, 7), 1, "get");
    T_ASSERT_STR_EQ(buffer, "3456", "a part of the value");
    teardown();
    return true;
}

static bool t_get_value_behind_the_end(void)
{
    char buffer[16];
    key_value value;

    setup();
    write_text("/key", "hello");
    value.data = buffer;
    value.size = sizeof(buffer);
    T_ASSERT_INT_EQ(sqlfs_get_value(fs, "/key", &value, 5, 10), -1,
                    "nothing to read");
    teardown();
    return true;
}

static bool t_value_of_missing_key(void)
{
    char buffer[16] = "abc";
    key_value value;

    setup();
    value.data = buffer;
    value.size = 3;
    T_ASSERT_INT_EQ(sqlfs_get_value(fs, "/missing", &value, 0, 3), 0, "get");
    T_ASSERT_INT_EQ(sqlfs_set_value(fs, "/missing", &value, 0, 3), 0, "set");
    T_ASSERT_INT_EQ(sqlfs_get_value(fs, "/no/dir", &value, 0, 3), 0, "get");
    T_ASSERT_INT_EQ(sqlfs_set_value(fs, "/no/dir", &value, 0, 3), 0, "set");
    T_ASSERT_FALSE(path_exists("/missing"), "key was not created");
    teardown();
    return true;
}

/* ---- tests: attributes ---- */

static bool t_get_and_set_attr(void)
{
    key_attr attr;

    setup();
    write_text("/key", "hello");
    memset(&attr, 0, sizeof(attr));
    T_ASSERT_INT_EQ(sqlfs_get_attr(fs, "/key", &attr), 1, "get");
    T_ASSERT_STR_EQ(attr.path, "/key", "path");
    T_ASSERT_STR_EQ(attr.type, TYPE_BLOB, "type");
    T_ASSERT_INT_EQ(attr.size, 5, "size");

    attr.uid = 1234;
    attr.gid = 5678;
    T_ASSERT_INT_EQ(sqlfs_set_attr(fs, "/key", &attr), 1, "set");
    clean_attr(&attr);
    T_ASSERT_INT_EQ(sqlfs_get_attr(fs, "/key", &attr), 1, "get again");
    T_ASSERT_INT_EQ(attr.uid, 1234, "uid");
    T_ASSERT_INT_EQ(attr.gid, 5678, "gid");
    T_ASSERT_INT_EQ(attr.size, 5, "size is unchanged");
    clean_attr(&attr);
    teardown();
    return true;
}

static bool t_attr_of_missing_key(void)
{
    key_attr attr;

    setup();
    memset(&attr, 0, sizeof(attr));
    T_ASSERT_INT_EQ(sqlfs_get_attr(fs, "/missing", &attr), -1, "get");
    T_ASSERT_INT_EQ(sqlfs_set_attr(fs, "/missing", &attr), 0, "set");
    T_ASSERT_INT_EQ(sqlfs_get_attr(fs, "/no/dir", &attr), -1, "get");
    T_ASSERT_INT_EQ(sqlfs_set_attr(fs, "/no/dir", &attr), 0, "set");
    teardown();
    return true;
}

static bool t_set_type(void)
{
    key_attr attr;

    setup();
    write_text("/key", "5");
    T_ASSERT_INT_EQ(sqlfs_set_type(fs, "/key", TYPE_INT), 1, "set type");
    memset(&attr, 0, sizeof(attr));
    T_ASSERT_INT_EQ(sqlfs_get_attr(fs, "/key", &attr), 1, "get");
    T_ASSERT_STR_EQ(attr.type, TYPE_INT, "new type");
    clean_attr(&attr);
    T_ASSERT_INT_EQ(sqlfs_set_type(fs, "/missing", TYPE_INT), 0, "missing key");
    T_ASSERT_INT_EQ(sqlfs_set_type(fs, "/no/dir", TYPE_INT), 0, "missing dir");
    teardown();
    return true;
}

/* ---- tests: list keys ---- */

static bool t_list_keys(void)
{
    int count = 0;

    setup();
    write_text("/a1", "x");
    write_text("/a2", "x");
    write_text("/b1", "x");
    T_ASSERT_INT_EQ(sqlfs_list_keys(fs, "/a*", &count, count_entry), 0, "list");
    T_ASSERT_INT_EQ(count, 2, "two keys match");

    count = 0;
    T_ASSERT_INT_EQ(sqlfs_list_keys(fs, "/x*", &count, count_entry), 0, "list");
    T_ASSERT_INT_EQ(count, 0, "no key matches");

    count = 0;
    sqlfs_list_keys(fs, "/*", &count, stop_after_first_entry);
    T_ASSERT_INT_EQ(count, 1, "the callback can stop the list");
    teardown();
    return true;
}

/* ---- tests: delete a whole directory ---- */

static bool t_del_tree(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/dir", 0755);
    sqlfs_proc_mkdir(fs, "/dir/sub", 0755);
    write_text("/dir/file", "x");
    write_text("/dir/sub/file", "x");
    write_text("/dir2", "x");
    T_ASSERT_INT_EQ(sqlfs_del_tree(fs, "/dir"), 0, "delete");
    T_ASSERT_FALSE(path_exists("/dir"), "directory is gone");
    T_ASSERT_FALSE(path_exists("/dir/sub/file"), "file is gone");
    T_ASSERT_TRUE(path_exists("/dir2"), "similar name still exists");

    char *json = sqlfs_query_json(fs, "SELECT key FROM value_data");
    T_ASSERT_STR_EQ(json, "[{\"key\":\"/dir2\"}]", "data is deleted too");
    sqlfs_free_string(json);
    teardown();
    return true;
}

static bool t_del_tree_with_exclusion(void)
{
    setup();
    sqlfs_proc_mkdir(fs, "/dir", 0755);
    write_text("/dir/keep", "hello");
    write_text("/dir/delete", "x");
    T_ASSERT_INT_EQ(sqlfs_del_tree_with_exclusion(fs, "/dir", "keep"), 0, "1");
    T_ASSERT_TRUE(path_exists("/dir"), "directory still exists");
    T_ASSERT_TRUE(path_exists("/dir/keep"), "excluded file still exists");
    T_ASSERT_FALSE(path_exists("/dir/delete"), "other file is gone");

    /* nothing matches the exclusion: the directory is deleted too */
    T_ASSERT_INT_EQ(sqlfs_del_tree_with_exclusion(fs, "/dir", "none"), 0, "2");
    T_ASSERT_FALSE(path_exists("/dir"), "directory is gone");
    teardown();
    return true;
}

static bool t_del_tree_of_missing_key(void)
{
    setup();
    T_ASSERT_INT_EQ(sqlfs_del_tree(fs, "/missing"), -ENOENT, "del_tree");
    T_ASSERT_INT_EQ(sqlfs_del_tree_with_exclusion(fs, "/missing", "x"),
                    -ENOENT, "del_tree_with_exclusion");
    teardown();
    return true;
}

/* ---- main ---- */

int main(void)
{
    printf(C_BOLD "\n   SQLFS  -  Key / Value Tests\n\n" C_RESET);

    TEST_SUITE("values");
    RUN_TEST(t_set_and_get_value);
    RUN_TEST(t_get_value_behind_the_end);
    RUN_TEST(t_value_of_missing_key);
    SUITE_END();

    TEST_SUITE("attributes");
    RUN_TEST(t_get_and_set_attr);
    RUN_TEST(t_attr_of_missing_key);
    RUN_TEST(t_set_type);
    SUITE_END();

    TEST_SUITE("keys");
    RUN_TEST(t_list_keys);
    RUN_TEST(t_del_tree);
    RUN_TEST(t_del_tree_with_exclusion);
    RUN_TEST(t_del_tree_of_missing_key);
    SUITE_END();

    return test_summary("Key / Value");
}
