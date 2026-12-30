#ifndef KESTREL_WS_H
#define KESTREL_WS_H

#include <stddef.h>
#include <openssl/ssl.h>

typedef struct {
    char host[160];
    char path[512];
    char port[8];
    int fd;
    SSL_CTX *ctx;
    SSL *ssl;
    unsigned char *rx;
    size_t rx_cap;
    size_t rx_off;
    size_t rx_len;
    unsigned char *frag;
    size_t frag_cap;
    size_t frag_len;
    int frag_opcode;
    int connected;
    char err[256];
    char sec_key[32];
} WsClient;

/* Connects and completes TLS + HTTP upgrade. Returns 0 on success, -1 on error. */
int ws_connect(WsClient *ws, const char *url, int timeout_ms);
void ws_close(WsClient *ws);
int ws_send_text(WsClient *ws, const char *text, size_t len);
int ws_send_binary(WsClient *ws, const unsigned char *data, size_t len);
int ws_ping(WsClient *ws);
/* Returns 1 on message (caller frees *data), 0 on timeout, -1 on close/error.
 * opcode is 1 (text) or 2 (binary). */
int ws_recv_message(WsClient *ws, unsigned char **data, size_t *len, int *opcode, int timeout_ms);

#endif
