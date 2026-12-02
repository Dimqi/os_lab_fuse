#ifndef TASKS_H
#define TASKS_H

#include <stdbool.h>
#include <stddef.h>

struct task {
    char filename[sizeof("2147483647.txt")];
    bool done;
    char *text;
    size_t size;
};

struct task_list {
    struct task *items;
    size_t count;
};

/* The output list must be empty. It stays empty on failure. */
int tasks_load(const char *path, struct task_list *out);
void tasks_free(struct task_list *list);
const struct task *tasks_find(const struct task_list *list, const char *filename);

#endif
