#define _GNU_SOURCE
#define FUSE_USE_VERSION 31
#include "google_tasks.h"
#include "notifications.h"

#include <errno.h>
#include <fcntl.h>
#include <fuse.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WRITE_LIMIT 65536
#define TASK_TITLE_LIMIT 250
#define NEW_LIST_NAME ".new-list.json"
#define NEW_TASK_NAME ".new.json"
#define NOTIFICATIONS_NAME "notifications"

enum kind { ROOT, LIST, TASK, NEW_LIST, NEW_TASK, NOTIFICATIONS, EMAIL_CONFIG };

struct node {
    enum kind kind;
    union {
        char api[600];
        char list_id[256];
    };
};

struct opened {
    struct node node;
    char *data;
    size_t size;
    bool writable;
    bool committed;
    int error;
};

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;

static int list_tasks(const char *id, json_t **items)
{
    char path[512];
    snprintf(path, sizeof(path), TASKS_PATH "%s/tasks" TASKS_QUERY, id);
    return google_items(path, items);
}

static const char *entry_title(json_t *item, size_t max_length, bool root)
{
    const char *title = json_field(item, "title");
    if (!title || !*title || *title == '.' || *title == '@' || strlen(title) > max_length ||
        strchr(title, '/') || (root && strcmp(title, NOTIFICATIONS_NAME) == 0))
        return NULL;
    return title;
}

static int directory_names(const char *list_id, json_t **names)
{
    json_t *items = NULL;
    int result = list_id ? list_tasks(list_id, &items)
                         : google_items(LISTS_PATH "?maxResults=1000", &items);
    if (result < 0)
        return result;

    const char *suffix = list_id ? ".json" : "";
    size_t max_title_length = list_id ? TASK_TITLE_LIMIT : 255;
    json_t *titles = json_object();
    json_t *entries = json_object();
    if (!titles || !entries)
        result = -ENOMEM;

    size_t index;
    json_t *item;
    json_array_foreach(items, index, item) {
        if (result < 0)
            break;
        const char *id = json_field(item, "id");
        const char *title = entry_title(item, max_title_length, !list_id);
        if (id && *id && title && !json_is_true(json_object_get(item, "deleted")) &&
            json_object_set(titles, title, json_boolean(!json_object_get(titles, title))) < 0)
            result = -ENOMEM;
    }

    json_array_foreach(items, index, item) {
        if (result < 0)
            break;
        const char *id = json_field(item, "id");
        if (!id || !*id || json_is_true(json_object_get(item, "deleted")))
            continue;
        if (list_id && json_string_length(json_object_get(item, "title")) > TASK_TITLE_LIMIT)
            continue;
        const char *title = entry_title(item, max_title_length, !list_id);
        char name[256];
        int length;
        if (title && json_is_true(json_object_get(titles, title))) {
            length = snprintf(name, sizeof(name), "%s%s", title, suffix);
        } else {
            char *encoded = google_escape(id);
            if (!encoded) {
                result = -ENOMEM;
                break;
            }
            length = title ? snprintf(name, sizeof(name), "@%s [%s]%s", title, encoded, suffix) : -1;
            if (length < 0 || (size_t)length >= sizeof(name))
                length = snprintf(name, sizeof(name), "@%s%s", encoded, suffix);
            free(encoded);
        }
        if (length >= 0 && (size_t)length < sizeof(name) &&
            json_object_set(entries, name, json_object_get(item, "id")) < 0)
            result = -ENOMEM;
    }

    json_decref(titles);
    json_decref(items);
    if (result == 0)
        *names = entries;
    else
        json_decref(entries);
    return result;
}

static int lookup_id(const char *list_id, const char *name, char **encoded)
{
    json_t *names;
    int result = directory_names(list_id, &names);
    if (result < 0)
        return result;
    const char *id = json_field(names, name);
    if (!id)
        result = -ENOENT;
    else if (!(*encoded = google_escape(id)))
        result = -ENOMEM;
    json_decref(names);
    return result;
}

static int parse(const char *path, struct node *node)
{
    if (!path || *path != '/')
        return -ENOENT;
    if (strcmp(path, "/" NOTIFICATIONS_NAME) == 0) {
        node->kind = NOTIFICATIONS;
        return 0;
    }
    if (strcmp(path, "/" NOTIFICATIONS_NAME "/" NOTIFY_CONFIG_FILE) == 0) {
        node->kind = EMAIL_CONFIG;
        return 0;
    }
    const char *list = path + 1;
    const char *slash = strchr(list, '/');
    if (!*list || strcmp(list, NEW_LIST_NAME) == 0) {
        node->kind = *list ? NEW_LIST : ROOT;
        strcpy(node->api, LISTS_PATH);
        return 0;
    }

    size_t length = slash ? (size_t)(slash - list) : strlen(list);
    char list_name[256];
    if (!length || length >= sizeof(list_name))
        return -ENOENT;
    const char *name = slash ? slash + 1 : NULL;
    bool new_task = name && strcmp(name, NEW_TASK_NAME) == 0;
    if (name && !new_task) {
        size_t size = strlen(name);
        if (size <= 5 || size > 255 || strchr(name, '/') || strcmp(name + size - 5, ".json"))
            return -ENOENT;
    }

    memcpy(list_name, list, length);
    list_name[length] = '\0';
    char *list_id;
    int result = lookup_id(NULL, list_name, &list_id);
    if (result < 0)
        return result;

    if (strlen(list_id) >= sizeof(node->list_id)) {
        result = -ENAMETOOLONG;
    } else if (!name) {
        node->kind = LIST;
        strcpy(node->list_id, list_id);
    } else if (new_task) {
        node->kind = NEW_TASK;
        snprintf(node->api, sizeof(node->api), TASKS_PATH "%s/tasks", list_id);
    } else {
        char *task_id;
        result = lookup_id(list_id, name, &task_id);
        if (result == 0) {
            node->kind = TASK;
            int written = snprintf(node->api, sizeof(node->api), TASKS_PATH "%s/tasks/%s",
                                   list_id, task_id);
            if (written < 0 || (size_t)written >= sizeof(node->api))
                result = -ENAMETOOLONG;
            free(task_id);
        }
    }
    free(list_id);
    return result;
}

static struct opened *handle(const struct fuse_file_info *fi)
{
    return (struct opened *)(uintptr_t)fi->fh;
}

static bool is_directory(enum kind kind)
{
    return kind == ROOT || kind == LIST || kind == NOTIFICATIONS;
}

static int file_json(const struct node *node, char **data)
{
    json_t *value;
    int result = node->kind == EMAIL_CONFIG ? notify_read_config(&value)
                                           : google_request("GET", node->api, NULL, &value);
    if (result == 0 && node->kind == TASK && !json_field(value, "id"))
        result = -EIO;
    if (result == 0 && node->kind == TASK && json_is_true(json_object_get(value, "deleted")))
        result = -ENOENT;
    if (result == 0) {
        char *json = json_dumps(value, JSON_INDENT(2));
        if (!json || asprintf(data, "%s\n", json) < 0)
            result = -ENOMEM;
        free(json);
    }
    json_decref(value);
    return result;
}

static int fs_getattr(const char *path, struct stat *info, struct fuse_file_info *fi)
{
    struct node node;
    char *data = NULL;
    int result = 0;
    size_t size = 0;
    pthread_mutex_lock(&mutex);
    if (fi && fi->fh) {
        struct opened *file = handle(fi);
        node = file->node;
        size = file->size;
    } else {
        result = parse(path, &node);
        if (result == 0 && (node.kind == TASK || node.kind == EMAIL_CONFIG)) {
            result = file_json(&node, &data);
            if (result == 0) {
                size = strlen(data);
                free(data);
            }
        }
    }
    if (result == 0) {
        bool directory = is_directory(node.kind);
        mode_t mode = node.kind == EMAIL_CONFIG ? 0600 : node.kind == TASK ? 0644 : 0222;
        *info = (struct stat){
            .st_mode = directory ? S_IFDIR | 0755
                                   : S_IFREG | mode,
            .st_nlink = directory ? 2 : 1,
            .st_uid = getuid(), .st_gid = getgid(), .st_size = (off_t)size,
        };
    }
    pthread_mutex_unlock(&mutex);
    return result;
}

static int fs_readdir(const char *path, void *buffer, fuse_fill_dir_t fill, off_t offset,
                      struct fuse_file_info *fi, enum fuse_readdir_flags flags)
{
    (void)offset;
    (void)fi;
    (void)flags;
    struct node node;
    json_t *items = NULL;
    pthread_mutex_lock(&mutex);
    int result = parse(path, &node);
    if (result == 0) {
        if (node.kind == ROOT)
            result = directory_names(NULL, &items);
        else if (node.kind == LIST)
            result = directory_names(node.list_id, &items);
        else if (node.kind != NOTIFICATIONS)
            result = -ENOTDIR;
    }
    if (result == 0) {
        const char *control = node.kind == ROOT ? NEW_LIST_NAME :
                              node.kind == LIST ? NEW_TASK_NAME : NOTIFY_CONFIG_FILE;
        if (fill(buffer, ".", NULL, 0, 0) || fill(buffer, "..", NULL, 0, 0) ||
            fill(buffer, control, NULL, 0, 0) ||
            (node.kind == ROOT && fill(buffer, NOTIFICATIONS_NAME, NULL, 0, 0)))
            result = -ENOMEM;
        const char *name;
        json_t *id;
        json_object_foreach(items, name, id) {
            if (result < 0 || fill(buffer, name, NULL, 0, 0)) {
                result = -ENOMEM;
                break;
            }
        }
    }
    json_decref(items);
    pthread_mutex_unlock(&mutex);
    return result;
}

static int fs_open(const char *path, struct fuse_file_info *fi)
{
    if (fi->flags & O_APPEND)
        return -EINVAL;
    struct opened *file = calloc(1, sizeof(*file));
    if (!file)
        return -ENOMEM;

    file->writable = (fi->flags & O_ACCMODE) != O_RDONLY;
    pthread_mutex_lock(&mutex);
    int result = parse(path, &file->node);
    if (result == 0 && is_directory(file->node.kind))
        result = -EISDIR;
    if (result == 0 && file->writable && !(fi->flags & O_TRUNC))
        result = -EINVAL;
    if (result == 0 && (file->node.kind == TASK || file->node.kind == EMAIL_CONFIG)) {
        if (file->writable && file->node.kind == TASK)
            result = google_request("GET", file->node.api, NULL, NULL);
        else if (!file->writable) {
            result = file_json(&file->node, &file->data);
            if (result == 0)
                file->size = strlen(file->data);
        }
    } else if (result == 0 && !file->writable) {
        result = -EACCES;
    }
    pthread_mutex_unlock(&mutex);

    if (result == 0) {
        fi->fh = (uint64_t)(uintptr_t)file;
        fi->direct_io = 1;
    } else {
        free(file->data);
        free(file);
    }
    return result;
}

static int fs_read(const char *path, char *buffer, size_t size, off_t offset,
                   struct fuse_file_info *fi)
{
    (void)path;
    const struct opened *file = handle(fi);
    if (file->writable)
        return -EBADF;
    if (offset < 0)
        return -EINVAL;
    if ((uintmax_t)offset >= file->size)
        return 0;
    size_t available = file->size - (size_t)offset;
    if (size > available)
        size = available;
    memcpy(buffer, file->data + offset, size);
    return (int)size;
}

static int fs_write(const char *path, const char *buffer, size_t size, off_t offset,
                    struct fuse_file_info *fi)
{
    (void)path;
    struct opened *file = handle(fi);
    pthread_mutex_lock(&mutex);
    int result = file->error;
    if (!file->writable || file->committed) {
        result = -EBADF;
    } else if (result == 0) {
        if (offset < 0 || (uintmax_t)offset != file->size) {
            result = file->error = -EINVAL;
        } else if (size > WRITE_LIMIT - file->size) {
            result = file->error = -EFBIG;
        } else if (size) {
            char *data = realloc(file->data, file->size + size);
            if (!data) {
                result = file->error = -ENOMEM;
            } else {
                memcpy(data + file->size, buffer, size);
                file->data = data;
                file->size += size;
                result = (int)size;
            }
        }
    }
    pthread_mutex_unlock(&mutex);
    return result;
}

static int fs_flush(const char *path, struct fuse_file_info *fi)
{
    (void)path;
    struct opened *file = handle(fi);
    pthread_mutex_lock(&mutex);
    if (file->writable && file->size && !file->committed && !file->error) {
        file->committed = true;
        json_t *input = json_loadb(file->data, file->size, JSON_REJECT_DUPLICATES, NULL);
        const json_t *title = json_object_get(input, "title");
        if (!json_is_object(input)) {
            file->error = -EINVAL;
        } else if (file->node.kind == EMAIL_CONFIG) {
            file->error = notify_write_config(input);
        } else if (file->node.kind != NEW_LIST &&
                   json_string_length(title) > TASK_TITLE_LIMIT) {
            file->error = -ENAMETOOLONG;
        } else {
            const char *method = file->node.kind == TASK ? "PATCH" : "POST";
            file->error = google_request(method, file->node.api, input, NULL);
        }
        json_decref(input);
    }
    int result = file->error;
    pthread_mutex_unlock(&mutex);
    return result;
}

static int fs_fsync(const char *path, int datasync, struct fuse_file_info *fi)
{
    (void)datasync;
    return fs_flush(path, fi);
}

static int fs_release(const char *path, struct fuse_file_info *fi)
{
    (void)path;
    struct opened *file = handle(fi);
    free(file->data);
    free(file);
    return 0;
}

static int fs_unlink(const char *path)
{
    struct node node;
    pthread_mutex_lock(&mutex);
    int result = parse(path, &node);
    if (result == 0)
        result = node.kind == TASK ? google_request("DELETE", node.api, NULL, NULL) : -EPERM;
    pthread_mutex_unlock(&mutex);
    return result;
}

static int fs_rmdir(const char *path)
{
    struct node node;
    json_t *items = NULL;
    pthread_mutex_lock(&mutex);
    int result = parse(path, &node);
    if (result == 0)
        result = node.kind == LIST ? list_tasks(node.list_id, &items) : -ENOTDIR;
    if (result == 0) {
        char api[300];
        snprintf(api, sizeof(api), LISTS_PATH "/%s", node.list_id);
        result = json_array_size(items) ? -ENOTEMPTY : google_request("DELETE", api, NULL, NULL);
    }
    json_decref(items);
    pthread_mutex_unlock(&mutex);
    return result;
}

static void *fs_init(struct fuse_conn_info *connection, struct fuse_config *config)
{
    (void)connection;
    config->attr_timeout = 0;
    config->entry_timeout = 0;
    config->negative_timeout = 0;
    config->hard_remove = 1;
    return NULL;
}

static const struct fuse_operations operations = {
    .init = fs_init,
    .getattr = fs_getattr,
    .readdir = fs_readdir,
    .open = fs_open,
    .read = fs_read,
    .write = fs_write,
    .flush = fs_flush,
    .fsync = fs_fsync,
    .release = fs_release,
    .unlink = fs_unlink,
    .rmdir = fs_rmdir,
};

int main(int argc, char **argv)
{
    int result = google_init(getenv("TASKSFS_ACCESS_TOKEN"));
    if (result < 0) {
        fprintf(stderr, "Google Tasks: %s. Set TASKSFS_ACCESS_TOKEN.\n", strerror(-result));
        return EXIT_FAILURE;
    }
    result = fuse_main(argc, argv, &operations, NULL);
    google_cleanup();
    return result;
}
