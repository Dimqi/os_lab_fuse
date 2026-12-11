#define _GNU_SOURCE
#include "google_tasks.h"

#include <curl/curl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GOOGLE_TASKS_ORIGIN
#define GOOGLE_TASKS_ORIGIN "https://tasks.googleapis.com"
#endif
#ifndef GMAIL_ORIGIN
#define GMAIL_ORIGIN "https://gmail.googleapis.com"
#endif

struct response {
    char *bytes;
    size_t size;
};

static CURL *curl;
static const char *access_token;

char *google_escape(const char *value)
{
    char *escaped = curl_easy_escape(curl, value, 0);
    char *copy = NULL;
    if (escaped && escaped[0] == '.') {
        if (asprintf(&copy, "%%2E%s", escaped + 1) < 0)
            copy = NULL;
    } else if (escaped) {
        copy = strdup(escaped);
    }
    curl_free(escaped);
    return copy;
}

static size_t receive(char *bytes, size_t size, size_t count, void *argument)
{
    struct response *response = argument;
    if (size && count > (8 * 1024 * 1024 - response->size) / size)
        return 0;
    size_t length = size * count;
    char *buffer = realloc(response->bytes, response->size + length + 1);
    if (!buffer)
        return 0;
    memcpy(buffer + response->size, bytes, length);
    response->size += length;
    buffer[response->size] = '\0';
    response->bytes = buffer;
    return length;
}

static int http(const char *method, const char *url, const char *type, const char *body,
                const char *bearer, long *status, json_t **output)
{
    struct response response = {0};
    *output = NULL;
    struct curl_slist *headers = type ? curl_slist_append(NULL, type) : NULL;
    if (type && !headers)
        return -ENOMEM;
    if (bearer) {
        char *authorization;
        if (asprintf(&authorization, "Authorization: Bearer %s", bearer) < 0) {
            curl_slist_free_all(headers);
            return -ENOMEM;
        }
        struct curl_slist *list = curl_slist_append(headers, authorization);
        free(authorization);
        if (!list) {
            curl_slist_free_all(headers);
            return -ENOMEM;
        }
        headers = list;
    }
    curl_easy_reset(curl);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_PATH_AS_IS, 1L);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    if (body || strcmp(method, "POST") == 0)
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body ? body : "");

    CURLcode outcome = curl_easy_perform(curl);
    int result = outcome == CURLE_OK ? 0 : (outcome == CURLE_OPERATION_TIMEDOUT ? -ETIMEDOUT : -EIO);
    if (result == 0) {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, status);
        if (*status >= 200 && *status < 300 && response.size) {
            *output = json_loadb(response.bytes, response.size, JSON_REJECT_DUPLICATES, NULL);
            if (!*output)
                result = -EIO;
        }
    }
    curl_easy_reset(curl);
    free(response.bytes);
    curl_slist_free_all(headers);
    return result;
}

int google_init(const char *token)
{
    if (!token || !*token || strpbrk(token, "\r\n"))
        return -EINVAL;
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        return -EIO;
    curl = curl_easy_init();
    if (!curl) {
        curl_global_cleanup();
        return -ENOMEM;
    }
    access_token = token;
    return 0;
}

void google_cleanup(void)
{
    curl_easy_cleanup(curl);
    curl_global_cleanup();
}
static int http_error(long status)
{
    switch (status) {
    case 400: case 422: return -EINVAL;
    case 401: case 403: return -EACCES;
    case 404: case 410: return -ENOENT;
    case 409: return -EEXIST;
    case 429: case 503: return -EAGAIN;
    default: return -EIO;
    }
}

static int request_json(const char *origin, const char *method, const char *path,
                        json_t *input, json_t **output)
{
    if (output)
        *output = NULL;
    if (!path)
        return -ENOMEM;
    int result;
    char *url;
    if (asprintf(&url, "%s%s", origin, path) < 0)
        return -ENOMEM;
    char *body = input ? json_dumps(input, JSON_COMPACT) : NULL;
    const char *type = input ? "Content-Type: application/json" : NULL;
    json_t *response = NULL;
    long status = 0;
    if (input && !body)
        result = -ENOMEM;
    else {
        result = http(method, url, type, body, access_token, &status, &response);
        if (result == 0 && (status < 200 || status >= 300))
            result = http_error(status);
    }
    if (result == 0 && output)
        *output = response;
    else
        json_decref(response);
    free(url);
    free(body);
    return result;
}

int google_request(const char *method, const char *path, json_t *input, json_t **output)
{
    return request_json(GOOGLE_TASKS_ORIGIN, method, path, input, output);
}

int gmail_send_raw(const char *raw)
{
    json_t *message = json_pack("{s:s}", "raw", raw);
    if (!message)
        return -ENOMEM;
    int result = request_json(GMAIL_ORIGIN, "POST", "/gmail/v1/users/me/messages/send",
                              message, NULL);
    json_decref(message);
    return result;
}

int google_items(const char *path, json_t **items)
{
    *items = NULL;
    json_t *all = json_array();
    if (!all)
        return -ENOMEM;
    char *query = path ? strdup(path) : NULL;
    int result = query ? 0 : -ENOMEM;
    for (size_t page = 0; query; ++page) {
        json_t *response;
        result = google_request("GET", query, NULL, &response);
        free(query);
        query = NULL;
        if (result < 0)
            break;
        json_t *batch = json_object_get(response, "items");
        const char *next = json_field(response, "nextPageToken");
        if (!json_is_object(response) || (batch && !json_is_array(batch)))
            result = -EIO;
        else if (batch && json_array_extend(all, batch) < 0)
            result = -ENOMEM;
        else if (next && *next) {
            char *token = google_escape(next);
            if (!token || page >= 10000 ||
                asprintf(&query, "%s%cpageToken=%s", path, strchr(path, '?') ? '&' : '?', token) < 0) {
                query = NULL;
                result = -EIO;
            }
            free(token);
        }
        json_decref(response);
        if (result < 0)
            break;
    }
    if (result == 0)
        *items = all;
    else
        json_decref(all);
    return result;
}
