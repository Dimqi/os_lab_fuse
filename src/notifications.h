#ifndef NOTIFICATIONS_H
#define NOTIFICATIONS_H

#include <jansson.h>
#include <stdbool.h>

#define NOTIFY_CONFIG_FILE "email.json"
#define NOTIFY_SENT_FILE "last-sent.json"

bool notify_valid_address(const char *address);
int notify_read_config(json_t **config);
int notify_write_config(json_t *config);
int notify_state_read(const char *name, json_t **value);
int notify_state_write(const char *name, const json_t *value);
int notify_lock(void);

#endif
