#ifndef KESTREL_HTTP_H
#define KESTREL_HTTP_H

#include <stddef.h>

typedef struct {
    int status;
    char *body;
    size_t len;
    char error[256];
} HttpResponse;

/* HTTPS request. headers is a raw string of extra header lines, each ending CRLF. */
int http_request(const char *method, const char *url, const char *headers,
                 const char *body, int timeout_s, HttpResponse *resp);
void http_response_free(HttpResponse *resp);

#endif
