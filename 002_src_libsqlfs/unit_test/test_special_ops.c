/*
 * test_special_ops.c - file system functions that are rarely used, and
 * calls that must be refused.
 */
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "test_framework.h"
#include "../sqlfs.h"

#define DB "_test_special_ops.db"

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

/* the size of a file, or -1 if it does not exist */
static long file_size(const char *path)
{
    sqlfs_stat st;
    if (sqlfs_proc_getattr(fs, path, &st) != 0)
    {
        return -1;
    }
    return (long)st.st_size;
}

/* ---- tests: create files ---- */

static bool t_mknod_regular_file(void)
{
    sqlfs_stat st;

    setup();
    T_ASSERT_INT_EQ(sqlfs_proc_mknod(fs, "/node", S_IFREG | 0640, 0), 0, "mknod");
    T_ASSERT_INT_EQ(sqlfs_proc_getattr(fs, "/node", &st), 0, "getattr");
    T_ASSERT_TRUE(S_ISREG(st.st_mode), "is a regular file");
    T_ASSERT_INT_EQ(st.st_mode & 0777, 0640, "mode");
    T_ASSERT_INT_EQ(st.st_size, 0, "is empty");
    T_ASSERT_INT_EQ(sqlfs_proc_mknod(fs, "/node", S_IFREG | 0640, 0), -EEXIST,
                    "the same name again");
    teardown();
    return true;
}

static bool t_mknod_refuses_devices(void)
{
    setup();
    T_ASSERT_INT_EQ(sqlfs_proc_mknod(fs, "/c", S_IFCHR | 0640, 0), -EACCES, "char");
    T_ASSERT_INT_EQ(sqlfs_proc_mknod(fs, "/b", S_IFBLK | 0640, 0), -EACCES, "block");
    T_ASSERT_INT_EQ(sqlfs_proc_mknod(fs, "/n", 0640, 0), -EINVAL, "no type");
    T_ASSERT_INT_EQ(file_size("/c"), -1, "nothing was created");
    teardown();
    return true;
}

static bool t_create_new_file(void)
{
    struct fuse_file_info fi = { 0 };
    sqlfs_stat st;

    setup();
    T_ASSERT_INT_EQ(sqlfs_proc_create(fs, "/new", 0600, &fi), 0, "create");
    T_ASSERT_INT_EQ(sqlfs_proc_getattr(fs, "/new", &st), 0, "getattr");
    T_ASSERT_INT_EQ(st.st_mode & 0777, 0600, "mode");
    T_ASSERT_INT_EQ(st.st_size, 0, "is empty");
    teardown();
    return true;
}

static bool t_create_is_refused(void)
{
    struct fuse_file_info fi = { 0 };

    setup();
    write_text("/file", "x");
    sqlfs_proc_mkdir(fs, "/dir", 0755);

    fi.flags = O_EXCL;
    T_ASSERT_INT_EQ(sqlfs_proc_create(fs, "/file", 0600, &fi), -EEXIST,
                    "the file exists and O_EXCL is used");
    fi.flags = 0;
    T_ASSERT_INT_EQ(sqlfs_proc_create(fs, "/dir", 0600, &fi), -EISDIR,
                    "this is a directory");
    fi.direct_io = 1;
    T_ASSERT_INT_EQ(sqlfs_proc_create(fs, "/new", 0600, &fi), -EACCES,
                    "direct_io is not supported");
    teardown();
    return true;
}

static bool t_missing_parent_dirs_are_created(void)
{
    setup();
    write_text("/a/b/c/file", "hello");
    T_ASSERT_INT_EQ(file_size("/a/b/c/file"), 5, "file");
    T_ASSERT_INT_EQ(sqlfs_is_dir(fs, "/a"), 1, "first directory");
    T_ASSERT_INT_EQ(sqlfs_is_dir(fs, "/a/b/c"), 1, "last directory");
    teardown();
    return true;
}

/* ---- tests: open ---- */

static bool t_open_is_refused(void)
{
    struct fuse_file_info fi = { 0 };

    setup();
    sqlfs_proc_mkdir(fs, "/dir", 0755);
    fi.flags = O_RDONLY;
    T_ASSERT_INT_EQ(sqlfs_proc_open(fs, "/missing", &fi), -ENOENT, "read");
    fi.flags = O_RDWR;
    T_ASSERT_INT_EQ(sqlfs_proc_open(fs, "/missing", &fi), -ENOENT, "write");
    T_ASSERT_INT_EQ(sqlfs_proc_open(fs, "/no/dir", &fi), -ENOENT, "no parent");
    T_ASSERT_INT_EQ(sqlfs_proc_open(fs, "/dir", &fi), -EISDIR, "directory");
    fi.direct_io = 1;
    T_ASSERT_INT_EQ(sqlfs_proc_open(fs, "/dir", &fi), -EACCES, "direct_io");
    teardown();
    return true;
}

/* ---- tests: operations on the wrong type of file ---- */

static bool t_wrong_file_type_is_refused(void)
{
    char buffer[8];
    int count = 0;

    setup();
    write_text("/file", "hello");
    sqlfs_proc_mkdir(fs, "/dir", 0755);

    T_ASSERT_INT_EQ(sqlfs_proc_read(fs, "/dir", buffer, 8, 0, NULL), -EISDIR, "read");
    T_ASSERT_INT_EQ(sqlfs_proc_write(fs, "/dir", "x", 1, 0, O_RDWR), -EISDIR, "write");
    T_ASSERT_INT_EQ(sqlfs_proc_unlink(fs, "/dir"), -EISDIR, "unlink");
    T_ASSERT_INT_EQ(sqlfs_proc_readdir(fs, "/file", &count, NULL, 0, NULL),
                    -ENOTDIR, "readdir");
    T_ASSERT_INT_EQ(sqlfs_proc_readlink(fs, "/file", buffer, 8), -EINVAL, "readlink");
    T_ASSERT_INT_EQ(sqlfs_is_dir(fs, "/dir"), 1, "directory still exists");
    T_ASSERT_INT_EQ(file_size("/file"), 5, "file is unchanged");
    teardown();
    return true;
}

static bool t_missing_file_gives_enoent(void)
{
    char buffer[8];
    struct utimbuf times = { 1, 1 };

    setup();
    T_ASSERT_INT_EQ(sqlfs_proc_read(fs, "/x", buffer, 8, 0, NULL), -ENOENT, "read");
    T_ASSERT_INT_EQ(sqlfs_proc_truncate(fs, "/x", 1), -ENOENT, "truncate");
    T_ASSERT_INT_EQ(sqlfs_proc_unlink(fs, "/x"), -ENOENT, "unlink");
    T_ASSERT_INT_EQ(sqlfs_proc_readlink(fs, "/x", buffer, 8), -ENOENT, "readlink");
    T_ASSERT_INT_EQ(sqlfs_proc_utime(fs, "/x", &times), -ENOENT, "utime");
    T_ASSERT_INT_EQ(sqlfs_proc_chmod(fs, "/x", 0644), -ENOENT, "chmod");
    T_ASSERT_INT_EQ(sqlfs_proc_chown(fs, "/x", 1, 1), -ENOENT, "chown");
    teardown();
    return true;
}

/* ---- tests: links ---- */

static bool t_hard_link_is_refused(void)
{
    setup();
    write_text("/file", "x");
    T_ASSERT_INT_EQ(sqlfs_proc_link(fs, "/file", "/link"), -EACCES, "link");
    T_ASSERT_INT_EQ(file_size("/link"), -1, "nothing was created");
    teardown();
    return true;
}

static bool t_symlink_over_existing_file(void)
{
    setup();
    write_text("/file", "hello");
    T_ASSERT_INT_EQ(sqlfs_proc_symlink(fs, "/target", "/file"), -EEXIST, "symlink");
    T_ASSERT_INT_EQ(file_size("/file"), 5, "file is unchanged");
    teardown();
    return true;
}

/* the result is cut off, but it always ends with a 0 byte */
static bool t_readlink_with_small_buffer(void)
{
    char buffer[8];

    setup();
    memset(buffer, 'x', sizeof(buffer));
    T_ASSERT_INT_EQ(sqlfs_proc_symlink(fs, "/long_target", "/link"), 0, "symlink");
    T_ASSERT_INT_EQ(sqlfs_proc_readlink(fs, "/link", buffer, 5), 0, "readlink");
    T_ASSERT_STR_EQ(buffer, "/lon", "4 characters and a 0 byte");
    T_ASSERT_INT_EQ(buffer[5], 'x', "nothing is written behind the buffer");
    teardown();
    return true;
}

/* ---- tests: other functions ---- */

static bool t_statfs_fsync_release(void)
{
    struct statvfs st;

    setup();
    memset(&st, 0, sizeof(st));
    T_ASSERT_INT_EQ(sqlfs_proc_statfs(fs, "/", &st), 0, "statfs");
    T_ASSERT_TRUE(st.f_bsize > 0, "f_bsize");
    T_ASSERT_TRUE(st.f_frsize > 0, "f_frsize");
    T_ASSERT_INT_EQ(sqlfs_proc_fsync(fs, "/", 0, NULL), 0, "fsync");
    T_ASSERT_INT_EQ(sqlfs_proc_release(fs, "/", NULL), 0, "release");
    teardown();
    return true;
}

/* only the outermost transaction writes to the database */
static bool t_nested_transactions(void)
{
    setup();
    T_ASSERT_INT_EQ(sqlfs_begin_transaction(fs), 1, "begin 1");
    T_ASSERT_INT_EQ(sqlfs_begin_transaction(fs), 1, "begin 2");
    sqlfs_proc_mkdir(fs, "/dir", 0755);
    T_ASSERT_INT_EQ(sqlfs_complete_transaction(fs, 1), 1, "commit 2");
    T_ASSERT_INT_EQ(sqlfs_is_dir(fs, "/dir"), 1, "visible in the transaction");
    T_ASSERT_INT_EQ(sqlfs_complete_transaction(fs, 0), 1, "rollback 1");
    T_ASSERT_INT_EQ(sqlfs_is_dir(fs, "/dir"), 0, "all is rolled back");
    teardown();
    return true;
}

static bool t_rollback_restores_old_data(void)
{
    char buffer[8] = { 0 };

    setup();
    write_text("/file", "old");
    sqlfs_begin_transaction(fs);
    write_text("/file", "new data");
    sqlfs_proc_rename(fs, "/file", "/renamed");
    sqlfs_complete_transaction(fs, 0);

    T_ASSERT_INT_EQ(sqlfs_proc_read(fs, "/file", buffer, 7, 0, NULL), 3, "size");
    T_ASSERT_STR_EQ(buffer, "old", "old data is back");
    T_ASSERT_INT_EQ(file_size("/renamed"), -1, "new name is gone");
    teardown();
    return true;
}

/* ---- main ---- */

int main(void)
{
    printf(C_BOLD "\n   SQLFS  -  Special Operations Tests\n\n" C_RESET);

    TEST_SUITE("create and open");
    RUN_TEST(t_mknod_regular_file);
    RUN_TEST(t_mknod_refuses_devices);
    RUN_TEST(t_create_new_file);
    RUN_TEST(t_create_is_refused);
    RUN_TEST(t_missing_parent_dirs_are_created);
    RUN_TEST(t_open_is_refused);
    SUITE_END();

    TEST_SUITE("wrong calls");
    RUN_TEST(t_wrong_file_type_is_refused);
    RUN_TEST(t_missing_file_gives_enoent);
    SUITE_END();

    TEST_SUITE("links");
    RUN_TEST(t_hard_link_is_refused);
    RUN_TEST(t_symlink_over_existing_file);
    RUN_TEST(t_readlink_with_small_buffer);
    SUITE_END();

    TEST_SUITE("other");
    RUN_TEST(t_statfs_fsync_release);
    RUN_TEST(t_nested_transactions);
    RUN_TEST(t_rollback_restores_old_data);
    SUITE_END();

    return test_summary("Special Operations");
}
