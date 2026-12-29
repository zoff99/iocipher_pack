/*
 * test_random_io.c - random file operations, compared to a simple model.
 *
 * The model is a normal memory buffer for every file. Each random write,
 * append, truncate, read and rename is done on sqlfs and on the model.
 * Afterwards both must be equal. This finds errors at block borders that
 * nobody thought of when writing the other tests.
 *
 * The random numbers always start with the same seed, so every run does
 * exactly the same steps and a failure can be repeated.
 */
#include <fcntl.h>
#include <unistd.h>
#include "test_framework.h"
#include "../sqlfs.h"

#define DB "_test_random_io.db"

#define FILE_COUNT 3
#define MAX_FILE_SIZE (5 * 8192 + 100)   /* sqlfs uses blocks of 8192 bytes */
#define MAX_WRITE_SIZE (2 * 8192 + 100)
#define STEPS_PER_SEED 1500
#define STEPS_BETWEEN_REOPEN 300

typedef struct
{
    char path[32];
    size_t size;
    char data[MAX_FILE_SIZE];
} model_file_t;

static sqlfs_t *fs;
static model_file_t model[FILE_COUNT];
static char io_buffer[MAX_FILE_SIZE];
static unsigned int random_state;

/* ---- small helpers ---- */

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

/* a small random number generator: same numbers on every system.
 * returns a number from 0 to limit - 1 */
static size_t random_below(size_t limit)
{
    random_state = random_state * 1103515245u + 12345u;
    return (size_t)((random_state >> 8) & 0xFFFFFF) % limit;
}

/* a random position, often exactly at or next to a block border */
static size_t random_position(size_t limit)
{
    size_t position = random_below(limit);
    if (random_below(3) == 0)
    {
        position = (position / 8192) * 8192 + random_below(3);
        if (position > 0)
        {
            position = position - 1;
        }
    }
    return position % limit;
}

static void fill_random(char *data, size_t size)
{
    for (size_t i = 0; i < size; i++)
    {
        data[i] = (char)random_below(256);
    }
}

/* ---- the random operations, all return true on success ---- */

static bool step_write(model_file_t *file)
{
    size_t offset = random_position(MAX_FILE_SIZE - MAX_WRITE_SIZE);
    size_t size = 1 + random_position(MAX_WRITE_SIZE - 1);

    fill_random(io_buffer, size);
    int rc = sqlfs_proc_write(fs, file->path, io_buffer, size, offset, O_RDWR);
    T_ASSERT_INT_EQ(rc, size, "write returns the number of bytes");

    /* a gap between the old end and the offset must be filled with 0 */
    if (offset > file->size)
    {
        memset(file->data + file->size, 0, offset - file->size);
    }
    memcpy(file->data + offset, io_buffer, size);
    if (offset + size > file->size)
    {
        file->size = offset + size;
    }
    return true;
}

static bool step_append(model_file_t *file)
{
    size_t size = 1 + random_below(9000);
    if (file->size + size > MAX_FILE_SIZE)
    {
        return true;
    }

    fill_random(io_buffer, size);
    int rc = sqlfs_proc_write(fs, file->path, io_buffer, size, 0,
                              O_RDWR | O_APPEND);
    T_ASSERT_INT_EQ(rc, size, "append returns the number of bytes");

    memcpy(file->data + file->size, io_buffer, size);
    file->size = file->size + size;
    return true;
}

static bool step_truncate(model_file_t *file)
{
    size_t new_size = random_position(MAX_FILE_SIZE);

    T_ASSERT_INT_EQ(sqlfs_proc_truncate(fs, file->path, new_size), 0, "truncate");

    if (new_size > file->size)
    {
        memset(file->data + file->size, 0, new_size - file->size);
    }
    file->size = new_size;
    return true;
}

static bool step_read(model_file_t *file)
{
    size_t offset = random_position(MAX_FILE_SIZE);
    size_t size = 1 + random_position(MAX_FILE_SIZE - 1);
    size_t expected = 0;

    if (offset < file->size)
    {
        expected = file->size - offset;
        if (expected > size)
        {
            expected = size;
        }
    }

    int rc = sqlfs_proc_read(fs, file->path, io_buffer, size, offset, NULL);
    T_ASSERT_INT_EQ(rc, expected, "read returns the number of bytes");
    if (expected > 0)
    {
        T_ASSERT_TRUE(memcmp(io_buffer, file->data + offset, expected) == 0,
                      "read returns the correct data");
    }
    return true;
}

static bool step_rename(model_file_t *file)
{
    char new_path[32];

    snprintf(new_path, sizeof(new_path), "/file_%lu", (unsigned long)random_state);
    T_ASSERT_INT_EQ(sqlfs_proc_rename(fs, file->path, new_path), 0, "rename");
    snprintf(file->path, sizeof(file->path), "%s", new_path);
    return true;
}

static bool do_random_step(model_file_t *file)
{
    switch (random_below(10))
    {
        case 0:
        case 1:
        case 2:
            return step_write(file);
        case 3:
        case 4:
            return step_append(file);
        case 5:
        case 6:
            return step_truncate(file);
        case 7:
            return step_rename(file);
        default:
            return step_read(file);
    }
}

/* The blocks in the database must have exactly the size of the file. If
 * they are larger, then truncate left old data of the user behind. */
static bool check_stored_size(model_file_t *file)
{
    char sql[160];
    char expected[64];

    snprintf(sql, sizeof(sql), "SELECT ifnull(sum(length(data_block)), 0) AS x "
             "FROM value_data WHERE key = '%s'", file->path);
    snprintf(expected, sizeof(expected), "[{\"x\":%lu}]", (unsigned long)file->size);
    char *json = sqlfs_query_json(fs, sql);
    T_ASSERT_STR_EQ(json, expected, "size of all blocks in the database");
    sqlfs_free_string(json);
    return true;
}

/* compare the size and all data of one file with the model */
static bool check_file(model_file_t *file)
{
    sqlfs_stat st;

    T_ASSERT_INT_EQ(sqlfs_proc_getattr(fs, file->path, &st), 0, "getattr");
    T_ASSERT_INT_EQ(st.st_size, file->size, "file size");
    int rc = sqlfs_proc_read(fs, file->path, io_buffer, MAX_FILE_SIZE, 0, NULL);
    T_ASSERT_INT_EQ(rc, file->size, "read the whole file");
    T_ASSERT_TRUE(memcmp(io_buffer, file->data, file->size) == 0,
                  "whole file is equal to the model");
    return check_stored_size(file);
}

static bool run_random_steps(unsigned int seed)
{
    random_state = seed;
    setup();

    for (int i = 0; i < FILE_COUNT; i++)
    {
        snprintf(model[i].path, sizeof(model[i].path), "/start_%d", i);
        model[i].size = 0;
        struct fuse_file_info fi = { 0 };
        fi.flags = O_RDWR | O_CREAT;
        T_ASSERT_INT_EQ(sqlfs_proc_open(fs, model[i].path, &fi), 0, "create");
    }

    for (int step = 1; step <= STEPS_PER_SEED; step++)
    {
        model_file_t *file = &model[random_below(FILE_COUNT)];
        if (!do_random_step(file) || !check_file(file))
        {
            printf("    seed %u, step %d, file %s\n", seed, step, file->path);
            return false;
        }

        if (step % STEPS_BETWEEN_REOPEN == 0)
        {
            /* all files must survive closing and opening the database */
            sqlfs_close(fs);
            T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "reopen");
            for (int i = 0; i < FILE_COUNT; i++)
            {
                T_ASSERT_TRUE(check_file(&model[i]), "file after reopen");
            }
        }
    }

    char *json = sqlfs_query_json(fs, "PRAGMA integrity_check");
    T_ASSERT_STR_EQ(json, "[{\"integrity_check\":\"ok\"}]", "integrity_check");
    sqlfs_free_string(json);
    teardown();
    return true;
}

/* ---- tests ---- */

static bool t_random_io_seed_1(void)
{
    return run_random_steps(1);
}

static bool t_random_io_seed_2(void)
{
    return run_random_steps(2);
}

static bool t_random_io_seed_3(void)
{
    return run_random_steps(3);
}

/* every combination of sizes and offsets next to a block border */
static bool t_all_sizes_around_block_border(void)
{
    const size_t sizes[] = { 1, 2, 8190, 8191, 8192, 8193, 16383, 16384, 16385 };
    const int count = (int)(sizeof(sizes) / sizeof(sizes[0]));
    model_file_t *file = &model[0];

    setup();
    random_state = 7;
    for (int o = 0; o < count; o++)
    {
        for (int s = 0; s < count; s++)
        {
            snprintf(file->path, sizeof(file->path), "/border_%d_%d", o, s);
            file->size = sizes[o] + sizes[s];
            memset(file->data, 0, sizes[o]);
            fill_random(file->data + sizes[o], sizes[s]);
            int rc = sqlfs_proc_write(fs, file->path, file->data + sizes[o],
                                      sizes[s], sizes[o], O_RDWR | O_CREAT);
            T_ASSERT_INT_EQ(rc, sizes[s], "write behind a gap");
            T_ASSERT_TRUE(check_file(file), "file with a gap");
        }
    }
    teardown();
    return true;
}

/* ---- main ---- */

int main(void)
{
    printf(C_BOLD "\n   SQLFS  -  Random I/O Tests\n\n" C_RESET);

    TEST_SUITE("random operations compared to a model");
    RUN_TEST(t_random_io_seed_1);
    RUN_TEST(t_random_io_seed_2);
    RUN_TEST(t_random_io_seed_3);
    SUITE_END();

    TEST_SUITE("block borders");
    RUN_TEST(t_all_sizes_around_block_border);
    SUITE_END();

    return test_summary("Random I/O");
}
