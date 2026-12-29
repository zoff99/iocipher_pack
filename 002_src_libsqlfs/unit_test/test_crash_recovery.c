/*
 * test_crash_recovery.c - kill the process, then open the database again.
 *
 * On Android an app can be killed at any time. A child process works on the
 * database and is killed with SIGKILL, so it can not clean up anything.
 * Afterwards the database must be healthy and all finished writes must
 * still be there.
 */
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include "test_framework.h"
#include "../sqlfs.h"

#define DB "_test_crash_recovery.db"
#define FILE_SIZE (3 * 8192 + 5)   /* more than one block of sqlfs */

static sqlfs_t *fs;
static char file_data[FILE_SIZE];
static char read_buffer[FILE_SIZE];

/* ---- small helpers ---- */

static void delete_db(void)
{
    unlink(DB);
    unlink(DB "-wal");
    unlink(DB "-shm");
    unlink(DB "-journal");
}

static void get_file_name(char *name, size_t name_size, int number)
{
    snprintf(name, name_size, "/file_%04d", number);
}

/* every file is filled with its own byte */
static bool write_file(int number)
{
    char name[32];

    get_file_name(name, sizeof(name), number);
    memset(file_data, number & 0xFF, FILE_SIZE);
    return sqlfs_proc_write(fs, name, file_data, FILE_SIZE, 0,
                            O_RDWR | O_CREAT) == FILE_SIZE;
}

static bool check_file(int number)
{
    char name[32];

    get_file_name(name, sizeof(name), number);
    memset(file_data, number & 0xFF, FILE_SIZE);
    if (sqlfs_proc_read(fs, name, read_buffer, FILE_SIZE, 0, NULL) != FILE_SIZE)
    {
        return false;
    }
    return memcmp(read_buffer, file_data, FILE_SIZE) == 0;
}

static bool check_integrity(void)
{
    char *json = sqlfs_query_json(fs, "PRAGMA integrity_check");
    T_ASSERT_STR_EQ(json, "[{\"integrity_check\":\"ok\"}]", "integrity_check");
    sqlfs_free_string(json);
    return true;
}

/* ---- what the child process does, these functions never return ---- */

/* write files and send one byte to the parent after every finished file */
static void child_writes_files(int pipe_fd)
{
    int number = 0;

    if (sqlfs_open(DB, &fs) != 1)
    {
        _exit(1);
    }
    while (write_file(number) && write(pipe_fd, "x", 1) == 1)
    {
        number++;
    }
    _exit(1);
}

/* write in a transaction, but never finish it */
static void child_never_commits(int pipe_fd)
{
    if (sqlfs_open(DB, &fs) == 1 && write_file(0))
    {
        sqlfs_begin_transaction(fs);
        write_file(1);
        sqlfs_proc_unlink(fs, "/file_0000");
        if (write(pipe_fd, "x", 1) == 1)
        {
            sleep(60);
        }
    }
    _exit(1);
}

/* compact again and again */
static void child_compacts(int pipe_fd)
{
    if (sqlfs_open(DB, &fs) == 1)
    {
        for (int i = 0; i < 40; i++)
        {
            write_file(i);
        }
        bool ok = write(pipe_fd, "x", 1) == 1;
        while (ok)
        {
            /* this file is not checked, it only gives compact some work */
            write_file(100);
            sqlfs_compact(fs);
            sqlfs_proc_unlink(fs, "/file_0100");
        }
    }
    _exit(1);
}

/* Start the child, wait until it has sent some bytes, wait a little more
 * and then kill it. Returns the number of bytes that were received. */
static int run_and_kill(void (*child_function)(int), int bytes_to_wait_for,
                        int more_microseconds)
{
    int fds[2];
    char byte;
    int received = 0;

    fflush(NULL);
    if (pipe(fds) != 0)
    {
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0)
    {
        return -1;
    }
    if (pid == 0)
    {
        close(fds[0]);
        alarm(60);   /* never run forever, even if the parent dies */
        child_function(fds[1]);
    }

    close(fds[1]);
    while (received < bytes_to_wait_for && read(fds[0], &byte, 1) == 1)
    {
        received++;
    }
    usleep(more_microseconds);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);

    /* files that were finished before the child was killed */
    while (read(fds[0], &byte, 1) == 1)
    {
        received++;
    }
    close(fds[0]);
    return received;
}

/* ---- tests ---- */

static bool t_kill_while_writing(void)
{
    /* kill at different times, so different steps are interrupted */
    for (int round = 0; round < 10; round++)
    {
        delete_db();
        int finished = run_and_kill(child_writes_files, 5 + round * 3, round * 700);
        T_ASSERT_TRUE(finished >= 5, "the child wrote some files");

        T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "open after the crash");
        T_ASSERT_TRUE(check_integrity(), "database is healthy");
        for (int i = 0; i < finished; i++)
        {
            T_ASSERT_TRUE(check_file(i), "finished file is complete");
        }
        T_ASSERT_TRUE(write_file(9999), "the database can be used again");
        sqlfs_close(fs);
    }
    delete_db();
    return true;
}

/* a file is written completely or not at all */
static bool t_no_half_written_file(void)
{
    char *json;

    delete_db();
    int finished = run_and_kill(child_writes_files, 10, 300);
    T_ASSERT_TRUE(finished >= 10, "the child wrote some files");
    T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "open after the crash");
    json = sqlfs_query_json(fs,
        "SELECT key FROM meta_data WHERE type = 'blob' AND size != 24581");
    T_ASSERT_STR_EQ(json, "[]", "all files have the full size");
    sqlfs_free_string(json);
    json = sqlfs_query_json(fs,
        "SELECT key FROM value_data WHERE key NOT IN (SELECT key FROM meta_data)");
    T_ASSERT_STR_EQ(json, "[]", "no data without a file");
    sqlfs_free_string(json);
    sqlfs_close(fs);
    delete_db();
    return true;
}

static bool t_kill_in_transaction(void)
{
    delete_db();
    T_ASSERT_INT_EQ(run_and_kill(child_never_commits, 1, 0), 1, "child is ready");
    T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "open after the crash");
    T_ASSERT_TRUE(check_integrity(), "database is healthy");
    T_ASSERT_TRUE(check_file(0), "deleted file is back");
    T_ASSERT_FALSE(check_file(1), "new file was never committed");
    sqlfs_close(fs);
    delete_db();
    return true;
}

static bool t_kill_while_compacting(void)
{
    for (int round = 0; round < 10; round++)
    {
        delete_db();
        T_ASSERT_INT_EQ(run_and_kill(child_compacts, 1, 1000 + round * 3000), 1,
                        "child is ready");
        T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "open after the crash");
        T_ASSERT_TRUE(check_integrity(), "database is healthy");
        for (int i = 0; i < 40; i++)
        {
            T_ASSERT_TRUE(check_file(i), "file is complete");
        }
        sqlfs_close(fs);
    }
    delete_db();
    return true;
}

/* ---- main ---- */

int main(void)
{
    printf(C_BOLD "\n   SQLFS  -  Crash Recovery Tests\n\n" C_RESET);

    TEST_SUITE("the process is killed");
    RUN_TEST(t_kill_while_writing);
    RUN_TEST(t_no_half_written_file);
    RUN_TEST(t_kill_in_transaction);
    RUN_TEST(t_kill_while_compacting);
    SUITE_END();

    return test_summary("Crash Recovery");
}
