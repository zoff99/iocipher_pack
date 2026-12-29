/*
 * test_random_tree.c - random directory operations, compared to the host.
 *
 * Every random mkdir, write, unlink, rmdir and rename is done in sqlfs and
 * in a normal temporary directory on the host disk. Afterwards both
 * directory trees must be equal.
 *
 * Only operations that are allowed are done here. What must happen for
 * operations that are not allowed is tested in the other files.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "test_framework.h"
#include "../sqlfs.h"

#define DB "_test_random_tree.db"
#define STEPS_PER_SEED 1500
#define STEPS_BETWEEN_CHECKS 25
#define PATH_SIZE 256

static sqlfs_t *fs;
static char host_dir[64];
static unsigned int random_state;

/* ---- small helpers ---- */

static size_t random_below(size_t limit)
{
    random_state = random_state * 1103515245u + 12345u;
    return (size_t)((random_state >> 8) & 0xFFFFFF) % limit;
}

/* "/a/b" -> "<host_dir>/a/b" */
static void get_host_path(const char *path, char *host_path)
{
    snprintf(host_path, PATH_SIZE, "%s%s", host_dir, path);
}

static bool host_exists(const char *path)
{
    char host_path[PATH_SIZE];
    struct stat st;

    get_host_path(path, host_path);
    return stat(host_path, &st) == 0;
}

static bool host_is_dir(const char *path)
{
    char host_path[PATH_SIZE];
    struct stat st;

    get_host_path(path, host_path);
    return stat(host_path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Make a random path with 1 to 3 parts, for example "/b/ab". Only a few
 * names are used, so the same path is hit again and again. Some names
 * start with the name of another one, because sqlfs searches by prefix. */
static void random_path(char *path)
{
    const char *names[] = { "a", "ab", "a b", "b", "B", "\xc3\xa4" };
    size_t parts = 1 + random_below(3);

    path[0] = '\0';
    for (size_t i = 0; i < parts; i++)
    {
        strcat(path, "/");
        strcat(path, names[random_below(6)]);
    }
}

/* returns true if the directory that contains this path exists */
static bool parent_exists(const char *path)
{
    char parent[PATH_SIZE];

    snprintf(parent, sizeof(parent), "%s", path);
    *strrchr(parent, '/') = '\0';
    return host_is_dir(parent);
}

/* ---- the random operations, all return true on success ---- */

static bool step_mkdir(const char *path)
{
    char host_path[PATH_SIZE];
    get_host_path(path, host_path);

    int host_rc = mkdir(host_path, 0755);
    int rc = sqlfs_proc_mkdir(fs, path, 0755);
    T_ASSERT_INT_EQ(rc == 0, host_rc == 0, "mkdir");
    return true;
}

static bool step_write_file(const char *path)
{
    char host_path[PATH_SIZE];
    char text[32];

    if (host_is_dir(path))
    {
        T_ASSERT_INT_EQ(sqlfs_proc_write(fs, path, "x", 1, 0, O_RDWR), -EISDIR,
                        "write to a directory");
        return true;
    }

    /* the text has always the same length, so old data is overwritten */
    snprintf(text, sizeof(text), "%010u", random_state);
    get_host_path(path, host_path);
    FILE *file = fopen(host_path, "wb");
    T_ASSERT_PTR_NOT_NULL(file, "create host file");
    fputs(text, file);
    fclose(file);
    T_ASSERT_INT_EQ(sqlfs_proc_write(fs, path, text, 10, 0, O_RDWR | O_CREAT),
                    10, "write");
    return true;
}

static bool step_remove(const char *path)
{
    char host_path[PATH_SIZE];
    get_host_path(path, host_path);

    if (!host_exists(path))
    {
        T_ASSERT_INT_EQ(sqlfs_proc_unlink(fs, path), -ENOENT, "unlink nothing");
    }
    else if (host_is_dir(path))
    {
        int host_rc = rmdir(host_path);
        int rc = sqlfs_proc_rmdir(fs, path);
        T_ASSERT_INT_EQ(rc == 0, host_rc == 0, "rmdir");
    }
    else
    {
        T_ASSERT_INT_EQ(unlink(host_path), 0, "unlink host file");
        T_ASSERT_INT_EQ(sqlfs_proc_unlink(fs, path), 0, "unlink");
    }
    return true;
}

static bool step_rename(const char *from, const char *to)
{
    char host_from[PATH_SIZE];
    char host_to[PATH_SIZE];
    size_t from_length = strlen(from);

    if (!host_exists(from) || strcmp(from, to) == 0)
    {
        return true;
    }
    /* a file may replace a file, all other targets must not exist */
    if (host_exists(to) && (host_is_dir(to) || host_is_dir(from)))
    {
        return true;
    }
    /* a directory can not be moved into itself */
    if (strncmp(from, to, from_length) == 0 && to[from_length] == '/')
    {
        return true;
    }

    get_host_path(from, host_from);
    get_host_path(to, host_to);
    T_ASSERT_INT_EQ(rename(host_from, host_to), 0, "rename on the host");
    T_ASSERT_INT_EQ(sqlfs_proc_rename(fs, from, to), 0, "rename");
    return true;
}

/* ---- compare both trees ---- */

/* called by sqlfs for every directory entry */
static int count_entry(void *buf, const char *name, const struct stat *st,
                       off_t off)
{
    int *count = (int *)buf;
    *count = *count + 1;
    return 0;
}

static bool check_file(const char *path)
{
    char host_path[PATH_SIZE];
    char host_text[32];
    char text[32];

    memset(host_text, 0, sizeof(host_text));
    memset(text, 0, sizeof(text));

    get_host_path(path, host_path);
    FILE *file = fopen(host_path, "rb");
    T_ASSERT_PTR_NOT_NULL(file, "open host file");
    size_t bytes = fread(host_text, 1, sizeof(host_text) - 1, file);
    fclose(file);

    T_ASSERT_INT_EQ(sqlfs_proc_read(fs, path, text, sizeof(text) - 1, 0, NULL),
                    bytes, "file size");
    T_ASSERT_STR_EQ(text, host_text, "file content");
    return true;
}

/* compare one directory and everything below it, use "" for the root */
static bool check_dir(const char *path)
{
    char host_path[PATH_SIZE];
    char child[PATH_SIZE + 260];
    struct dirent *entry;
    bool ok = true;
    int host_count = 0;
    int count = 0;

    get_host_path(path, host_path);
    DIR *dir = opendir(host_path);
    T_ASSERT_PTR_NOT_NULL(dir, "open host directory");
    while (ok && (entry = readdir(dir)) != NULL)
    {
        host_count++;   /* counts "." and ".." too, like sqlfs */
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
        {
            continue;
        }

        snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (host_is_dir(child))
        {
            ok = sqlfs_is_dir(fs, child) == 1 && check_dir(child);
        }
        else
        {
            ok = check_file(child);
        }
    }
    closedir(dir);
    T_ASSERT_TRUE(ok, "all entries are equal");

    const char *dir_path = (path[0] == '\0') ? "/" : path;
    T_ASSERT_INT_EQ(sqlfs_proc_readdir(fs, dir_path, &count, count_entry, 0,
                                       NULL), 0, "readdir");
    T_ASSERT_INT_EQ(count, host_count, "number of entries");
    return true;
}

static bool delete_host_tree(const char *host_path)
{
    char command[PATH_SIZE + 32];
    snprintf(command, sizeof(command), "rm -Rf '%s'", host_path);
    return system(command) == 0;
}

static bool run_random_steps(unsigned int seed)
{
    char path[PATH_SIZE];
    char path2[PATH_SIZE];
    bool ok = true;

    unlink(DB);
    unlink(DB "-wal");
    unlink(DB "-shm");
    snprintf(host_dir, sizeof(host_dir), "/tmp/sqlfs_tree_XXXXXX");
    T_ASSERT_PTR_NOT_NULL(mkdtemp(host_dir), "create host directory");
    T_ASSERT_INT_EQ(sqlfs_open(DB, &fs), 1, "open");

    random_state = seed;
    for (int step = 1; ok && step <= STEPS_PER_SEED; step++)
    {
        random_path(path);
        random_path(path2);
        /* sqlfs creates missing parent directories, the host does not */
        if (parent_exists(path) && parent_exists(path2))
        {
            switch (random_below(8))
            {
                case 0:
                case 1:
                    ok = step_mkdir(path);
                    break;
                case 2:
                case 3:
                    ok = step_write_file(path);
                    break;
                case 4:
                    ok = step_remove(path);
                    break;
                default:
                    ok = step_rename(path, path2);
                    break;
            }
        }

        if (ok && step % STEPS_BETWEEN_CHECKS == 0)
        {
            ok = check_dir("");
        }
        if (!ok)
        {
            printf("    seed %u, step %d, %s %s\n", seed, step, path, path2);
        }
    }

    sqlfs_close(fs);
    unlink(DB);
    delete_host_tree(host_dir);
    return ok;
}

/* ---- tests ---- */

static bool t_random_tree_seed_1(void)
{
    return run_random_steps(1);
}

static bool t_random_tree_seed_2(void)
{
    return run_random_steps(2);
}

static bool t_random_tree_seed_3(void)
{
    return run_random_steps(3);
}

/* ---- main ---- */

int main(void)
{
    printf(C_BOLD "\n   SQLFS  -  Random Directory Tree Tests\n\n" C_RESET);

    TEST_SUITE("random operations compared to the host");
    RUN_TEST(t_random_tree_seed_1);
    RUN_TEST(t_random_tree_seed_2);
    RUN_TEST(t_random_tree_seed_3);
    SUITE_END();

    return test_summary("Random Tree");
}
