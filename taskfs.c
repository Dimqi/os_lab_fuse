#define _DEFAULT_SOURCE
#define FUSE_USE_VERSION 31

#include "tasks.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <fuse.h>

struct taskfs {
    struct task_list tasks;
    uid_t uid;
    gid_t gid;
    time_t loaded_at;
};

static struct taskfs *filesystem(void)
{
    return fuse_get_context()->private_data;
}

static bool is_directory(const char *path)
{
    return strcmp(path, "/") == 0 || strcmp(path, "/todo") == 0 ||
           strcmp(path, "/done") == 0;
}

static const struct task *find_task(const char *path)
{
    bool done;
    const char *filename;
    if (strncmp(path, "/done/", sizeof("/done/") - 1) == 0) {
        done = true;
        filename = path + sizeof("/done/") - 1;
    } else if (strncmp(path, "/todo/", sizeof("/todo/") - 1) == 0) {
        done = false;
        filename = path + sizeof("/todo/") - 1;
    } else {
        return NULL;
    }

    const struct task *task = tasks_find(&filesystem()->tasks, filename);
    return task != NULL && task->done == done ? task : NULL;
}

static int taskfs_getattr(const char *path, struct stat *info,
                          struct fuse_file_info *file)
{
    (void)file;
    struct taskfs *fs = filesystem();
    memset(info, 0, sizeof(*info));

    if (is_directory(path)) {
        info->st_mode = S_IFDIR | 0555;
        info->st_nlink = strcmp(path, "/") == 0 ? 4 : 2;
    } else {
        const struct task *task = find_task(path);
        if (task == NULL) {
            return -ENOENT;
        }
        info->st_mode = S_IFREG | 0444;
        info->st_nlink = 1;
        info->st_size = (off_t)task->size;
    }

    info->st_uid = fs->uid;
    info->st_gid = fs->gid;
    info->st_atim.tv_sec = fs->loaded_at;
    info->st_mtim.tv_sec = fs->loaded_at;
    info->st_ctim.tv_sec = fs->loaded_at;
    return 0;
}

static int taskfs_readdir(const char *path, void *buffer, fuse_fill_dir_t fill,
                          off_t offset, struct fuse_file_info *file,
                          enum fuse_readdir_flags flags)
{
    (void)offset;
    (void)file;
    (void)flags;
    if (!is_directory(path)) {
        return find_task(path) != NULL ? -ENOTDIR : -ENOENT;
    }

    /* Zero offsets let libfuse buffer the complete listing. */
    if (fill(buffer, ".", NULL, 0, 0) || fill(buffer, "..", NULL, 0, 0)) {
        return 0;
    }
    if (strcmp(path, "/") == 0) {
        if (!fill(buffer, "todo", NULL, 0, 0)) {
            fill(buffer, "done", NULL, 0, 0);
        }
        return 0;
    }

    bool done = strcmp(path, "/done") == 0;
    const struct task_list *list = &filesystem()->tasks;
    for (size_t i = 0; i < list->count; ++i) {
        const struct task *task = &list->items[i];
        if (task->done == done && fill(buffer, task->filename, NULL, 0, 0)) {
            break;
        }
    }
    return 0;
}

static int taskfs_open(const char *path, struct fuse_file_info *file)
{
    if (is_directory(path)) {
        return -EISDIR;
    }
    if (find_task(path) == NULL) {
        return -ENOENT;
    }
    if ((file->flags & O_ACCMODE) != O_RDONLY || (file->flags & O_TRUNC)) {
        return -EROFS;
    }
    file->keep_cache = 1;
    return 0;
}

static int taskfs_read(const char *path, char *buffer, size_t size,
                       off_t offset, struct fuse_file_info *file)
{
    (void)file;
    if (is_directory(path)) {
        return -EISDIR;
    }
    const struct task *task = find_task(path);
    if (task == NULL) {
        return -ENOENT;
    }
    if (offset < 0) {
        return -EINVAL;
    }
    if ((uintmax_t)offset >= task->size) {
        return 0;
    }

    size_t start = (size_t)offset;
    size_t remaining = task->size - start;
    if (size > remaining) {
        size = remaining;
    }
    memcpy(buffer, task->text + start, size);
    return (int)size;
}

static const struct fuse_operations operations = {
    .getattr = taskfs_getattr,
    .readdir = taskfs_readdir,
    .open = taskfs_open,
    .read = taskfs_read,
};

static void usage(FILE *stream, const char *program)
{
    fprintf(stream, "Usage: %s <tasks.json> <mountpoint>\n", program);
}

int main(int argc, char **argv)
{
    if (argc == 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        usage(stdout, argv[0]);
        return 0;
    }
    if (argc != 3 || argv[2][0] == '-') {
        usage(stderr, argv[0]);
        return 1;
    }

    struct taskfs fs = {
        .uid = getuid(),
        .gid = getgid(),
    };
    if (tasks_load(argv[1], &fs.tasks) != 0) {
        return 1;
    }
    fs.loaded_at = time(NULL);

    char *fuse_argv[] = {
        argv[0], "-f", "-o", "ro,default_permissions,fsname=taskfs", argv[2], NULL,
    };
    int result = fuse_main(5, fuse_argv, &operations, &fs);
    tasks_free(&fs.tasks);
    return result;
}
