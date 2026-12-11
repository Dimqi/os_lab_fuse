#ifndef GOOGLE_TASKS_H
#define GOOGLE_TASKS_H

#include <jansson.h>

#define LISTS_PATH "/tasks/v1/users/@me/lists"
#define TASKS_PATH "/tasks/v1/lists/"
#define TASKS_QUERY "?maxResults=100&showCompleted=true&showHidden=true&showAssigned=true"

int google_init(const char *token);
void google_cleanup(void);
int google_request(const char *method, const char *path, json_t *input, json_t **output);
int gmail_send_raw(const char *raw);
int google_items(const char *path, json_t **items);
char *google_escape(const char *value);

static inline const char *json_field(const json_t *object, const char *key)
{
    return json_string_value(json_object_get(object, key));
}

#endif
