#define _GNU_SOURCE

#include "tasks.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jansson.h>

static json_t *read_json(const char *path)
{
    json_error_t error;
    json_t *root = json_load_file(path, JSON_REJECT_DUPLICATES, &error);
    if (root == NULL) {
        if (error.line > 0) {
            fprintf(stderr, "%s:%d:%d: JSON error: %s\n",
                    path, error.line, error.column, error.text);
        } else {
            fprintf(stderr, "%s: %s\n", path, error.text);
        }
    }
    return root;
}

static const char *parse_task(const json_t *object, struct task *task)
{
    if (!json_is_object(object)) {
        return "expected an object";
    }

    const json_t *id = json_object_get(object, "id");
    json_int_t number = json_integer_value(id);
    if (number < 1 || number > INT32_MAX) {
        return "'id' must be an integer between 1 and 2147483647";
    }

    const char *title = json_string_value(json_object_get(object, "title"));
    if (title == NULL) {
        return "'title' must be a string";
    }
    const char *description = json_string_value(json_object_get(object, "description"));
    if (description == NULL) {
        return "'description' must be a string";
    }
    const json_t *done = json_object_get(object, "done");
    if (!json_is_boolean(done)) {
        return "'done' must be a boolean";
    }

    int size = asprintf(&task->text, "%s\n\n%s\n", title, description);
    if (size < 0) {
        task->text = NULL;
        return "could not allocate file contents";
    }
    task->size = (size_t)size;
    task->done = json_is_true(done);
    snprintf(task->filename, sizeof(task->filename), "%" PRId32 ".txt", (int32_t)number);
    return NULL;
}

static int compare_tasks(const void *left, const void *right)
{
    const struct task *first = left;
    const struct task *second = right;
    return strcmp(first->filename, second->filename);
}

int tasks_load(const char *path, struct task_list *out)
{
    json_t *root = read_json(path);
    if (root == NULL) {
        return -1;
    }

    struct task_list list = {0};
    int result = -1;
    if (!json_is_array(root)) {
        fprintf(stderr, "%s: expected a JSON array\n", path);
        goto cleanup;
    }

    size_t count = json_array_size(root);
    if (count != 0) {
        list.items = calloc(count, sizeof(*list.items));
        if (list.items == NULL) {
            fprintf(stderr, "%s: out of memory\n", path);
            goto cleanup;
        }
    }

    for (size_t i = 0; i < count; ++i) {
        const char *error = parse_task(json_array_get(root, i), &list.items[i]);
        if (error != NULL) {
            fprintf(stderr, "%s: task %zu: %s\n", path, i + 1, error);
            goto cleanup;
        }
        ++list.count;
    }

    if (list.count > 1) {
        qsort(list.items, list.count, sizeof(*list.items), compare_tasks);
    }
    for (size_t i = 1; i < list.count; ++i) {
        if (compare_tasks(&list.items[i - 1], &list.items[i]) == 0) {
            fprintf(stderr, "%s: duplicate task ID for %s\n", path, list.items[i].filename);
            goto cleanup;
        }
    }

    *out = list;
    result = 0;

cleanup:
    json_decref(root);
    if (result != 0) {
        tasks_free(&list);
    }
    return result;
}

void tasks_free(struct task_list *list)
{
    for (size_t i = 0; i < list->count; ++i) {
        free(list->items[i].text);
    }
    free(list->items);
    *list = (struct task_list){0};
}

const struct task *tasks_find(const struct task_list *list, const char *filename)
{
    struct task key = {0};
    size_t length = strlen(filename);
    if (length >= sizeof(key.filename) || list->count == 0) {
        return NULL;
    }
    memcpy(key.filename, filename, length + 1);
    return bsearch(&key, list->items, list->count, sizeof(*list->items), compare_tasks);
}
