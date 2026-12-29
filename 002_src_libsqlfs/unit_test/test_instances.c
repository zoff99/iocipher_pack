/*
 * test_instances.c - every thread has its own instance (its own database
 * connection). Tests how these instances are created and closed.
 */
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>
#include "test_framework.h"
#include "../sqlfs.h"

#define DB "_test_instances.db"
#define THREAD_COUNT 6

static sqlfs_t *fs;

/* a barrier is a meeting point: threads wait there for each other */
static pthread_barrier_t opened_barrier;
static pthread_barrier_t closed_barrier;

static void delete_db(void)
{
    unlink(DB);
    unlink(DB "-wal");
    unlink(DB "-shm");
    unlink(DB "-journal");
}

/* use the database without opening it: sqlfs does it for this thread */
static bool use_database(void)
{
    sqlfs_stat st;
    return sqlfs_proc_getattr(NULL, "/", &st) == 0;
}

/* ---- threads ---- */

static void *thread_uses_database(void *arg)
{
    bool *ok = (bool *)arg;
    *ok = use_database();
    return NULL;
}

/* create an own directory with files, then rename and delete some */
static void *thread_does_many_things(void *arg)
{
    int number = *(int *)arg;
    int errors = 0;
    char dir[32];
    char path[64];
    char path2[64];

    snprintf(dir, sizeof(dir), "/thread_%d", number);
    if (sqlfs_proc_mkdir(NULL, dir, 0755) != 0)
    {
        errors++;
    }
    for (int i = 0; i < 20; i++)
    {
        snprintf(path, sizeof(path), "%s/old_%d", dir, i);
        snprintf(path2, sizeof(path2), "%s/new_%d", dir, i);
        if (sqlfs_proc_write(NULL, path, dir, 9, 0, O_RDWR | O_CREAT) != 9)
        {
            errors++;
        }
        if (sqlfs_proc_rename(NULL, path, path2) != 0)
        {
            errors++;
        }
        if (i % 2 == 1 && sqlfs_proc_unlink(NULL, path2) != 0)
        {
            errors++;
        }
    }
    *(int *)arg = errors;
    return NULL;
}

/* wait between using the database and the end of the thread */
static void *thread_waits_with_open_instance(void *arg)
{
    bool *ok = (bool *)arg;

    *ok = use_database();
    pthread_barrier_wait(&opened_barrier);   /* the instance is open now */
    pthread_barrier_wait(&closed_barrier);   /* wait for close_all() */
    return NULL;
}

/* ---- tests ---- */

/* when a thread ends, its instance must be closed automatically */
static bool t_instance_is_closed_when_thread_ends(void)
{
    pthread_t thread;
    bool ok = false;

    delete_db();
    T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "open");
    for (int i = 0; i < 5; i++)
    {
        pthread_create(&thread, NULL, thread_uses_database, &ok);
        pthread_join(thread, NULL);
        T_ASSERT_TRUE(ok, "the thread can use the database");
        T_ASSERT_INT_EQ(sqlfs_instance_count(), 1, "only the main instance");
    }
    T_ASSERT_INT_EQ(sqlfs_close(fs), 1, "close");
    delete_db();
    return true;
}

/* this is what unmount does: other threads still have open instances */
static bool t_close_all_with_waiting_threads(void)
{
    pthread_t threads[THREAD_COUNT];
    bool ok[THREAD_COUNT];

    delete_db();
    T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "open");
    pthread_barrier_init(&opened_barrier, NULL, 2);
    pthread_barrier_init(&closed_barrier, NULL, THREAD_COUNT + 1);
    for (int i = 0; i < THREAD_COUNT; i++)
    {
        /* one after the other, so that the instance count is exact */
        pthread_create(&threads[i], NULL, thread_waits_with_open_instance, &ok[i]);
        pthread_barrier_wait(&opened_barrier);
    }
    int count = sqlfs_instance_count();
    int rc = sqlfs_close_all();
    bool wal_exists = access(DB "-wal", F_OK) == 0;
    bool shm_exists = access(DB "-shm", F_OK) == 0;
    pthread_barrier_wait(&closed_barrier);
    for (int i = 0; i < THREAD_COUNT; i++)
    {
        pthread_join(threads[i], NULL);
        T_ASSERT_TRUE(ok[i], "the thread can use the database");
    }
    pthread_barrier_destroy(&opened_barrier);
    pthread_barrier_destroy(&closed_barrier);

    T_ASSERT_INT_EQ(count, THREAD_COUNT + 1, "all instances are open");
    T_ASSERT_INT_EQ(rc, 1, "close_all");
    T_ASSERT_INT_EQ(sqlfs_instance_count(), 0, "nothing is open");
    T_ASSERT_FALSE(wal_exists, "no -wal file is left");
    T_ASSERT_FALSE(shm_exists, "no -shm file is left");
    delete_db();
    return true;
}

static bool t_threads_work_at_the_same_time(void)
{
    pthread_t threads[THREAD_COUNT];
    int args[THREAD_COUNT];

    delete_db();
    T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "open");
    for (int i = 0; i < THREAD_COUNT; i++)
    {
        args[i] = i;
        pthread_create(&threads[i], NULL, thread_does_many_things, &args[i]);
    }
    for (int i = 0; i < THREAD_COUNT; i++)
    {
        pthread_join(threads[i], NULL);
    }
    for (int i = 0; i < THREAD_COUNT; i++)
    {
        T_ASSERT_INT_EQ(args[i], 0, "no errors in the thread");
    }

    /* every thread leaves 10 files, and all inode numbers are different */
    char *json = sqlfs_query_json(fs,
        "SELECT count(*) AS n, count(*) - count(DISTINCT inode) AS same "
        "FROM meta_data WHERE type = 'blob'");
    T_ASSERT_STR_EQ(json, "[{\"n\":60,\"same\":0}]", "files and inodes");
    sqlfs_free_string(json);
    sqlfs_close(fs);
    delete_db();
    return true;
}

/* open and close often: finds leaked file descriptors */
static bool t_open_close_does_not_leak_files(void)
{
    delete_db();
    int first_fd = dup(0);
    close(first_fd);
    for (int i = 0; i < 20; i++)
    {
        T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "open");
        T_ASSERT_TRUE(use_database(), "use");
        T_ASSERT_INT_EQ(sqlfs_close(fs), 1, "close");
    }
    int last_fd = dup(0);
    close(last_fd);
    T_ASSERT_INT_EQ(last_fd, first_fd, "all files are closed");
    delete_db();
    return true;
}

/* ---- main ---- */

int main(void)
{
    printf(C_BOLD "\n   SQLFS  -  Instance Tests\n\n" C_RESET);

    TEST_SUITE("one instance for every thread");
    RUN_TEST(t_instance_is_closed_when_thread_ends);
    RUN_TEST(t_close_all_with_waiting_threads);
    RUN_TEST(t_threads_work_at_the_same_time);
    RUN_TEST(t_open_close_does_not_leak_files);
    SUITE_END();

    return test_summary("Instances");
}
