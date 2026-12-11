#define _GNU_SOURCE
#include "google_tasks.h"
#include "notifications.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static char *base64(const char *data, size_t size, bool url)
{
    const char *alphabet = url ? "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
                               : "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *result = malloc(4 * ((size + 2) / 3) + 1);
    if (!result)
        return NULL;

    char *out = result;
    for (size_t i = 0; i < size; i += 3) {
        size_t remaining = size - i;
        unsigned value = (unsigned char)data[i] << 16;
        if (remaining > 1)
            value |= (unsigned char)data[i + 1] << 8;
        if (remaining > 2)
            value |= (unsigned char)data[i + 2];
        *out++ = alphabet[value >> 18];
        *out++ = alphabet[(value >> 12) & 63];
        if (remaining > 1)
            *out++ = alphabet[(value >> 6) & 63];
        else if (!url)
            *out++ = '=';
        if (remaining > 2)
            *out++ = alphabet[value & 63];
        else if (!url)
            *out++ = '=';
    }
    *out = '\0';
    return result;
}

static int add_tasks(FILE *body, const json_t *list, const char *today, size_t *count)
{
    const char *id = json_field(list, "id");
    if (!id || !*id)
        return -EIO;
    char *escaped = google_escape(id);
    if (!escaped)
        return -ENOMEM;
    char *path = NULL;
    int length = asprintf(&path, TASKS_PATH "%s/tasks" TASKS_QUERY, escaped);
    free(escaped);
    if (length < 0)
        return -ENOMEM;

    json_t *tasks;
    int result = google_items(path, &tasks);
    free(path);
    if (result < 0)
        return result;

    const char *list_title = json_field(list, "title");
    bool heading = false;
    size_t index;
    json_t *task;
    json_array_foreach(tasks, index, task) {
        const char *status = json_field(task, "status");
        const char *due = json_field(task, "due");
        if (!status || strcmp(status, "needsAction") != 0 ||
            !due || strncmp(due, today, 10) != 0 || due[10] != 'T' ||
            json_is_true(json_object_get(task, "deleted")))
            continue;
        if (!heading) {
            fprintf(body, "\r\n%s\r\n", list_title && *list_title ? list_title : id);
            heading = true;
        }
        const char *title = json_field(task, "title");
        fprintf(body, "- %s (%s)\r\n", title && *title ? title : "Untitled task", today);
        const char *link = json_field(task, "webViewLink");
        if (link && *link)
            fprintf(body, "  %s\r\n", link);
        ++*count;
    }
    json_decref(tasks);
    return ferror(body) ? -EIO : 0;
}

static int collect_tasks(const char *today, char **text, size_t *size, size_t *count)
{
    json_t *lists;
    int result = google_items(LISTS_PATH "?maxResults=1000", &lists);
    if (result < 0)
        return result;
    FILE *body = open_memstream(text, size);
    if (!body) {
        json_decref(lists);
        return -ENOMEM;
    }
    fprintf(body, "Google Tasks for %s\r\n", today);
    size_t index;
    json_t *list;
    json_array_foreach(lists, index, list) {
        result = add_tasks(body, list, today, count);
        if (result < 0)
            break;
    }
    if (fclose(body) == EOF && result == 0)
        result = -EIO;
    json_decref(lists);
    return result;
}

static int send_mail(const char *from, const char *to, const char *today,
                     const char *text, size_t size)
{
    char *encoded = base64(text, size, false);
    if (!encoded)
        return -ENOMEM;

    char *mime = NULL;
    size_t length = 0;
    FILE *message = open_memstream(&mime, &length);
    if (!message) {
        free(encoded);
        return -ENOMEM;
    }
    fprintf(message, "From: %s\r\nTo: %s\r\nSubject: Google Tasks for %s\r\n"
                     "MIME-Version: 1.0\r\nContent-Type: text/plain; charset=UTF-8\r\n"
                     "Content-Transfer-Encoding: base64\r\n\r\n", from, to, today);
    const char *line = encoded;
    for (size_t remaining = strlen(encoded); remaining;) {
        size_t width = remaining > 76 ? 76 : remaining;
        fwrite(line, 1, width, message);
        fputs("\r\n", message);
        line += width;
        remaining -= width;
    }
    free(encoded);
    bool failed = ferror(message);
    if (fclose(message) == EOF || failed) {
        free(mime);
        return -EIO;
    }
    char *raw = base64(mime, length, true);
    free(mime);
    if (!raw)
        return -ENOMEM;
    int result = gmail_send_raw(raw);
    free(raw);
    return result;
}

static int send_digest(const json_t *config, const char *today)
{
    const char *from = getenv("TASKSFS_GMAIL_FROM");
    if (!notify_valid_address(from))
        return -EINVAL;
    int result = google_init(getenv("TASKSFS_ACCESS_TOKEN"));
    if (result < 0)
        return result;

    char *text = NULL;
    size_t size = 0;
    size_t count = 0;
    result = collect_tasks(today, &text, &size, &count);
    if (result == 0 && count) {
        json_t *date = json_string(today);
        if (!date) {
            result = -ENOMEM;
        } else {
            result = send_mail(from, json_field(config, "to"), today, text, size);
            if (result == 0) {
                result = notify_state_write(NOTIFY_SENT_FILE, date);
                if (result < 0)
                    fprintf(stderr, "tasks-notify: Gmail accepted the message but saving the date failed.\n");
            }
            json_decref(date);
        }
    }
    free(text);
    google_cleanup();
    return result;
}

static int run(bool once)
{
    json_t *config;
    int result = notify_read_config(&config);
    if (result < 0)
        return result;

    time_t now = time(NULL);
    struct tm local;
    char today[11], clock[6];
    if (!localtime_r(&now, &local) || !strftime(today, sizeof(today), "%Y-%m-%d", &local) ||
        !strftime(clock, sizeof(clock), "%H:%M", &local)) {
        result = -EIO;
    } else if (json_is_true(json_object_get(config, "enabled")) &&
               (once || strcmp(clock, json_field(config, "send_at")) >= 0)) {
        json_t *sent;
        result = notify_state_read(NOTIFY_SENT_FILE, &sent);
        if (result == -ENOENT)
            result = 0;
        const char *sent_date = json_string_value(sent);
        if (result == 0 && sent && !sent_date)
            result = -EINVAL;
        if (result == 0 && (!sent_date || strcmp(sent_date, today) != 0))
            result = send_digest(config, today);
        json_decref(sent);
    }
    json_decref(config);
    return result;
}

int main(int argc, char **argv)
{
    bool once = argc == 2 && strcmp(argv[1], "--once") == 0;
    if (argc != 1 && !once) {
        fprintf(stderr, "Usage: %s [--once]\n", argv[0]);
        return EXIT_FAILURE;
    }
    int fd = notify_lock();
    int result = fd < 0 ? fd : run(once);
    if (fd >= 0)
        close(fd);
    if (result < 0) {
        fprintf(stderr, "tasks-notify: %s\n", strerror(-result));
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
