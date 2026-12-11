#define _GNU_SOURCE
#include "notifications.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static int state_path(const char *name, bool create, char **path)
{
    const char *directory = getenv("TASKSFS_STATE_DIR");
    char *allocated = NULL;
    if (!directory || !*directory) {
        const char *home = getenv("HOME");
        if (!home || !*home)
            return -EINVAL;
        if (asprintf(&allocated, "%s/.tasksfs", home) < 0)
            return -ENOMEM;
        directory = allocated;
    }

    int result = 0;
    if (*directory != '/')
        result = -EINVAL;
    else if (create && mkdir(directory, 0700) < 0 && errno != EEXIST)
        result = -errno;
    else if (asprintf(path, "%s/%s", directory, name) < 0)
        result = -ENOMEM;
    free(allocated);
    return result;
}

bool notify_valid_address(const char *address)
{
    if (!address || strlen(address) > 254)
        return false;
    const char *at = strchr(address, '@');
    const char *local = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-";
    const char *domain = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-";
    return at && at > address && at[1] && strspn(address, local) == (size_t)(at - address) &&
           strspn(at + 1, domain) == strlen(at + 1);
}

static bool digit(char value)
{
    return value >= '0' && value <= '9';
}

static bool valid_config(const json_t *config)
{
    if (json_object_size(config) != 3)
        return false;
    json_t *enabled = json_object_get(config, "enabled");
    const char *to = json_string_value(json_object_get(config, "to"));
    const char *time = json_string_value(json_object_get(config, "send_at"));
    if (!json_is_boolean(enabled) || !to ||
        (!notify_valid_address(to) && (*to || json_is_true(enabled))) ||
        !time || strlen(time) != 5 || time[2] != ':')
        return false;
    return digit(time[0]) && digit(time[1]) && digit(time[3]) && digit(time[4]) &&
           (time[0] - '0') * 10 + time[1] - '0' < 24 && time[3] < '6';
}

int notify_state_read(const char *name, json_t **value)
{
    *value = NULL;
    char *path;
    int result = state_path(name, false, &path);
    if (result < 0)
        return result;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    result = fd < 0 ? -errno : 0;
    free(path);
    if (result == 0) {
        *value = json_loadfd(fd, JSON_REJECT_DUPLICATES | JSON_DECODE_ANY, NULL);
        close(fd);
        if (!*value)
            result = -EINVAL;
    }
    return result;
}

int notify_state_write(const char *name, const json_t *value)
{
    char *path;
    int result = state_path(name, true, &path);
    if (result < 0)
        return result;

    char *temporary;
    if (asprintf(&temporary, "%s.XXXXXX", path) < 0) {
        free(path);
        return -ENOMEM;
    }
    int fd = mkstemp(temporary);
    if (fd < 0) {
        result = -errno;
    } else {
        if (json_dumpfd(value, fd, JSON_INDENT(2) | JSON_ENCODE_ANY) < 0)
            result = -EIO;
        if (result == 0 && fsync(fd) < 0)
            result = -errno;
        if (close(fd) < 0 && result == 0)
            result = -errno;
        if (result == 0 && rename(temporary, path) < 0)
            result = -errno;
        if (result < 0)
            unlink(temporary);
    }
    free(temporary);
    free(path);
    return result;
}

int notify_read_config(json_t **config)
{
    int result = notify_state_read(NOTIFY_CONFIG_FILE, config);
    if (result == -ENOENT) {
        *config = json_pack("{s:b,s:s,s:s}", "enabled", 0, "to", "", "send_at", "09:00");
        return *config ? 0 : -ENOMEM;
    }
    if (result == 0 && !valid_config(*config)) {
        json_decref(*config);
        *config = NULL;
        return -EINVAL;
    }
    return result;
}

int notify_write_config(json_t *config)
{
    return valid_config(config) ? notify_state_write(NOTIFY_CONFIG_FILE, config) : -EINVAL;
}

int notify_lock(void)
{
    char *path;
    int result = state_path("notify.lock", true, &path);
    if (result < 0)
        return result;
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    result = fd < 0 ? -errno : fd;
    free(path);
    if (fd >= 0 && flock(fd, LOCK_EX) < 0) {
        result = -errno;
        close(fd);
    }
    return result;
}
