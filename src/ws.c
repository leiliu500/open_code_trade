#include "ws.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <openssl/err.h>
#include <openssl/sha.h>
#include <openssl/rand.h>

static void ws_seterr(WsClient *ws, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ws->err, sizeof(ws->err), fmt, ap);
    va_end(ap);
}

static void ws_clear_buffers(WsClient *ws) {
    ws->rx_off = ws->rx_len = 0;
    ws->frag_len = 0;
    ws->frag_opcode = 0;
}

static int ws_poll(int fd, short events, int timeout_ms) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;
    int r;
    do { r = poll(&pfd, 1, timeout_ms); } while (r < 0 && errno == EINTR);
    if (r < 0) return -1;
    if (r == 0) return 0;
    if (pfd.revents & (POLLERR | POLLNVAL)) return -1;
    return 1;
}

static int ssl_write_all(WsClient *ws, const unsigned char *data, size_t len, int timeout_ms) {
    size_t off = 0;
    uint64_t deadline = mono_ns() + (uint64_t)timeout_ms * 1000000ULL;
    while (off < len) {
        int n = SSL_write(ws->ssl, data + off, (int)(len - off));
        if (n > 0) { off += (size_t)n; continue; }
        int e = SSL_get_error(ws->ssl, n);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
            uint64_t now = mono_ns();
            if (now >= deadline) { ws_seterr(ws, "ssl write timeout"); return -1; }
            int rem = (int)((deadline - now) / 1000000ULL);
            if (rem > 1000) rem = 1000;
            if (ws_poll(ws->fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, rem) < 0) {
                ws_seterr(ws, "ssl write poll error");
                return -1;
            }
            continue;
        }
        ws_seterr(ws, "ssl write error: %s", ERR_error_string(ERR_get_error(), NULL));
        return -1;
    }
    return 0;
}

static int ws_rx_reserve(WsClient *ws, size_t add) {
    if (ws->rx_off > 0 && (ws->rx_off == ws->rx_len)) {
        ws->rx_off = ws->rx_len = 0;
    }
    if (ws->rx_off > 65536) {
        memmove(ws->rx, ws->rx + ws->rx_off, ws->rx_len - ws->rx_off);
        ws->rx_len -= ws->rx_off;
        ws->rx_off = 0;
    }
    if (ws->rx_len + add <= ws->rx_cap) return 0;
    size_t nc = ws->rx_cap ? ws->rx_cap * 2 : 65536;
    while (nc < ws->rx_len + add) nc *= 2;
    unsigned char *p = realloc(ws->rx, nc);
    if (!p) return -1;
    ws->rx = p;
    ws->rx_cap = nc;
    return 0;
}

static int ws_send_frame(WsClient *ws, int opcode, const unsigned char *data, size_t len, int timeout_ms) {
    if (!ws->connected || !ws->ssl) return -1;
    unsigned char hdr[14];
    size_t hl = 0;
    hdr[hl++] = (unsigned char)(0x80 | (opcode & 0x0f));
    if (len <= 125) {
        hdr[hl++] = (unsigned char)(0x80 | len);
    } else if (len <= 65535) {
        hdr[hl++] = 0x80 | 126;
        hdr[hl++] = (unsigned char)(len >> 8);
        hdr[hl++] = (unsigned char)len;
    } else {
        hdr[hl++] = 0x80 | 127;
        uint64_t l = (uint64_t)len;
        for (int i = 7; i >= 0; i--) hdr[hl++] = (unsigned char)(l >> (i * 8));
    }
    unsigned char mask[4];
    if (RAND_bytes(mask, 4) != 1) {
        uint64_t r = (uint64_t)now_ns() ^ (uint64_t)(uintptr_t)ws;
        memcpy(mask, &r, 4);
    }
    memcpy(hdr + hl, mask, 4);
    hl += 4;
    unsigned char *frame = malloc(hl + len + 1);
    if (!frame) return -1;
    memcpy(frame, hdr, hl);
    for (size_t i = 0; i < len; i++) frame[hl + i] = data[i] ^ mask[i & 3];
    int r = ssl_write_all(ws, frame, hl + len, timeout_ms);
    free(frame);
    return r;
}

int ws_send_text(WsClient *ws, const char *text, size_t len) {
    return ws_send_frame(ws, 0x1, (const unsigned char *)text, len, 5000);
}

int ws_send_binary(WsClient *ws, const unsigned char *data, size_t len) {
    return ws_send_frame(ws, 0x2, data, len, 5000);
}

int ws_ping(WsClient *ws) {
    static const unsigned char p[1] = {0};
    return ws_send_frame(ws, 0x9, p, 0, 2000);
}

void ws_close(WsClient *ws) {
    if (ws->connected && ws->ssl) {
        unsigned char close_payload[2] = {0x03, 0xe8};
        ws_send_frame(ws, 0x8, close_payload, 2, 200);
    }
    if (ws->ssl) { SSL_free(ws->ssl); ws->ssl = NULL; }
    if (ws->ctx) { SSL_CTX_free(ws->ctx); ws->ctx = NULL; }
    if (ws->fd >= 0) { close(ws->fd); ws->fd = -1; }
    ws->connected = 0;
    ws_clear_buffers(ws);
}

static int parse_url(const char *url, char *host, size_t hcap, char *port, size_t pcap, char *path, size_t pathcap) {
    if (strncmp(url, "wss://", 6) != 0) return -1;
    const char *p = url + 6;
    const char *slash = strchr(p, '/');
    const char *host_end = slash ? slash : p + strlen(p);
    const char *colon = memchr(p, ':', (size_t)(host_end - p));
    size_t hl = colon ? (size_t)(colon - p) : (size_t)(host_end - p);
    if (hl == 0 || hl >= hcap) return -1;
    memcpy(host, p, hl); host[hl] = '\0';
    if (colon) {
        size_t pl = (size_t)(host_end - colon - 1);
        if (pl == 0 || pl >= pcap) return -1;
        memcpy(port, colon + 1, pl); port[pl] = '\0';
    } else {
        snprintf(port, pcap, "443");
    }
    if (slash) snprintf(path, pathcap, "%s", slash);
    else snprintf(path, pathcap, "/");
    return 0;
}

int ws_connect(WsClient *ws, const char *url, int timeout_ms) {
    memset(ws, 0, sizeof(*ws));
    ws->fd = -1;
    if (parse_url(url, ws->host, sizeof(ws->host), ws->port, sizeof(ws->port), ws->path, sizeof(ws->path)) != 0) {
        ws_seterr(ws, "invalid wss url: %s", url);
        return -1;
    }

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int gai = getaddrinfo(ws->host, ws->port, &hints, &res);
    if (gai != 0) {
        ws_seterr(ws, "dns %s: %s", ws->host, gai_strerror(gai));
        return -1;
    }

    uint64_t deadline = mono_ns() + (uint64_t)timeout_ms * 1000000ULL;
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s < 0) continue;
        int flags = fcntl(s, F_GETFL, 0);
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
        int r = connect(s, ai->ai_addr, ai->ai_addrlen);
        if (r < 0 && errno == EINPROGRESS) {
            int rem = (int)((deadline - mono_ns()) / 1000000ULL);
            if (rem < 1) rem = 1;
            int pr = ws_poll(s, POLLOUT, rem);
            if (pr > 0) {
                int soerr = 0; socklen_t sl = sizeof(soerr);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0) r = 0;
                else { errno = soerr; r = -1; }
            } else r = -1;
        }
        if (r == 0) {
            int one = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            fd = s;
            break;
        }
        close(s);
    }
    freeaddrinfo(res);
    if (fd < 0) {
        ws_seterr(ws, "tcp connect %s:%s failed: %s", ws->host, ws->port, strerror(errno));
        return -1;
    }
    ws->fd = fd;

    ws->ctx = SSL_CTX_new(TLS_client_method());
    if (!ws->ctx) { ws_seterr(ws, "SSL_CTX_new failed"); ws_close(ws); return -1; }
    SSL_CTX_set_verify(ws->ctx, SSL_VERIFY_PEER, NULL);
    SSL_CTX_set_default_verify_paths(ws->ctx);
    const char *capaths[] = {"/etc/ssl/cert.pem", "/usr/local/etc/openssl@3/cert.pem", "/usr/local/etc/ca-certificates/cert.pem", NULL};
    for (int i = 0; capaths[i]; i++) {
        if (access(capaths[i], R_OK) == 0) SSL_CTX_load_verify_locations(ws->ctx, capaths[i], NULL);
    }
    ws->ssl = SSL_new(ws->ctx);
    if (!ws->ssl) { ws_seterr(ws, "SSL_new failed"); ws_close(ws); return -1; }
    SSL_set_fd(ws->ssl, ws->fd);
    SSL_set_tlsext_host_name(ws->ssl, ws->host);
    SSL_set1_host(ws->ssl, ws->host);
    SSL_set_connect_state(ws->ssl);

    for (;;) {
        int r = SSL_connect(ws->ssl);
        if (r == 1) break;
        int e = SSL_get_error(ws->ssl, r);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
            int rem = (int)((deadline - mono_ns()) / 1000000ULL);
            if (rem <= 0) { ws_seterr(ws, "tls handshake timeout"); ws_close(ws); return -1; }
            if (rem > 1000) rem = 1000;
            int pr = ws_poll(ws->fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, rem);
            if (pr < 0) { ws_seterr(ws, "tls poll error"); ws_close(ws); return -1; }
            continue;
        }
        unsigned long ec = ERR_get_error();
        long vr = SSL_get_verify_result(ws->ssl);
        ws_seterr(ws, "tls handshake failed: %s (verify=%ld)", ec ? ERR_error_string(ec, NULL) : "unknown", vr);
        ws_close(ws);
        return -1;
    }

    unsigned char key_raw[16];
    if (RAND_bytes(key_raw, 16) != 1) {
        for (int i = 0; i < 16; i++) key_raw[i] = (unsigned char)(rand() & 0xff);
    }
    char key_b64[32];
    base64_encode(key_raw, 16, key_b64, sizeof(key_b64));
    snprintf(ws->sec_key, sizeof(ws->sec_key), "%s", key_b64);

    char req[2048];
    int default_port = (strcmp(ws->port, "443") == 0);
    int n = snprintf(req, sizeof(req),
        "GET %s HTTP/1.1\r\n"
        "Host: %s%s%s\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "User-Agent: KESTREL/1.0\r\n\r\n",
        ws->path, ws->host, default_port ? "" : ":", default_port ? "" : ws->port, ws->sec_key);
    if (n <= 0 || (size_t)n >= sizeof(req)) { ws_seterr(ws, "request too large"); ws_close(ws); return -1; }
    if (ssl_write_all(ws, (const unsigned char *)req, (size_t)n, timeout_ms) != 0) {
        ws_close(ws);
        return -1;
    }

    char resp[8192];
    size_t have = 0;
    char *hend = NULL;
    while (!hend) {
        if (have >= sizeof(resp) - 1) { ws_seterr(ws, "handshake response too large"); ws_close(ws); return -1; }
        int r = SSL_read(ws->ssl, resp + have, (int)(sizeof(resp) - 1 - have));
        if (r > 0) {
            have += (size_t)r;
            resp[have] = '\0';
            hend = strstr(resp, "\r\n\r\n");
            continue;
        }
        int e = SSL_get_error(ws->ssl, r);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
            int rem = (int)((deadline - mono_ns()) / 1000000ULL);
            if (rem <= 0) { ws_seterr(ws, "handshake response timeout"); ws_close(ws); return -1; }
            if (rem > 1000) rem = 1000;
            int pr = ws_poll(ws->fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, rem);
            if (pr < 0) { ws_seterr(ws, "handshake poll error"); ws_close(ws); return -1; }
            continue;
        }
        ws_seterr(ws, "handshake read failed: %s", ERR_error_string(ERR_get_error(), NULL));
        ws_close(ws);
        return -1;
    }
    if (strncmp(resp, "HTTP/1.1 101", 12) != 0 && strncmp(resp, "HTTP/1.0 101", 12) != 0) {
        char *eol = strstr(resp, "\r\n");
        if (eol) *eol = '\0';
        ws_seterr(ws, "upgrade rejected: %.160s", resp);
        ws_close(ws);
        return -1;
    }
    size_t hdr_len = (size_t)(hend - resp) + 4;
    size_t leftover = have - hdr_len;
    if (leftover > 0) {
        if (ws_rx_reserve(ws, leftover) != 0) { ws_seterr(ws, "oom"); ws_close(ws); return -1; }
        memcpy(ws->rx, resp + hdr_len, leftover);
        ws->rx_len = leftover;
        ws->rx_off = 0;
    }
    ws->connected = 1;
    return 0;
}

/* Reads more bytes into rx buffer. Returns 1 if data read, 0 timeout, -1 error. */
static int ws_read_more(WsClient *ws, int timeout_ms) {
    if (ws_rx_reserve(ws, 16384) != 0) { ws_seterr(ws, "oom"); return -1; }
    uint64_t deadline = mono_ns() + (uint64_t)timeout_ms * 1000000ULL;
    for (;;) {
        if (ws->rx_len + 16384 > ws->rx_cap) {
            if (ws_rx_reserve(ws, 32768) != 0) return -1;
        }
        int maxread = (int)(ws->rx_cap - ws->rx_len);
        if (maxread > 32768) maxread = 32768;
        int n = SSL_read(ws->ssl, ws->rx + ws->rx_len, maxread);
        if (n > 0) {
            ws->rx_len += (size_t)n;
            return 1;
        }
        int e = SSL_get_error(ws->ssl, n);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
            uint64_t now = mono_ns();
            if (now >= deadline) return 0;
            int rem = (int)((deadline - now) / 1000000ULL);
            if (rem > 500) rem = 500;
            int pr = ws_poll(ws->fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, rem);
            if (pr < 0) { ws_seterr(ws, "poll error"); return -1; }
            continue;
        }
        if (e == SSL_ERROR_ZERO_RETURN) ws_seterr(ws, "tls closed");
        else if (e == SSL_ERROR_SYSCALL) ws_seterr(ws, "tls syscall: %s", strerror(errno));
        else ws_seterr(ws, "tls read error: %s", ERR_error_string(ERR_get_error(), NULL));
        return -1;
    }
}

/* Attempts to parse one complete frame. Returns 1 if a frame was parsed into out, 0 need more data, -1 error. */
static int ws_parse_frame(WsClient *ws, unsigned char **out, size_t *out_len, int *opcode) {
    *out = NULL; *out_len = 0; *opcode = 0;
    size_t avail = ws->rx_len - ws->rx_off;
    if (avail < 2) return 0;
    const unsigned char *p = ws->rx + ws->rx_off;
    int fin = (p[0] & 0x80) != 0;
    int op = p[0] & 0x0f;
    int masked = (p[1] & 0x80) != 0;
    uint64_t plen = p[1] & 0x7f;
    size_t off = 2;
    if (plen == 126) {
        if (avail < 4) return 0;
        plen = ((uint64_t)p[2] << 8) | p[3];
        off = 4;
    } else if (plen == 127) {
        if (avail < 10) return 0;
        plen = 0;
        for (int i = 0; i < 8; i++) plen = (plen << 8) | p[2 + i];
        off = 10;
    }
    if (plen > 16ULL * 1024 * 1024) { ws_seterr(ws, "frame too large"); return -1; }
    unsigned char mask[4] = {0, 0, 0, 0};
    if (masked) {
        if (avail < off + 4) return 0;
        memcpy(mask, p + off, 4);
        off += 4;
    }
    if (avail < off + (size_t)plen) return 0;
    unsigned char *payload = malloc((size_t)plen + 1);
    if (!payload) { ws_seterr(ws, "oom"); return -1; }
    memcpy(payload, p + off, (size_t)plen);
    if (masked) for (size_t i = 0; i < (size_t)plen; i++) payload[i] ^= mask[i & 3];
    payload[plen] = '\0';
    ws->rx_off += off + (size_t)plen;
    if (ws->rx_off >= ws->rx_len) ws->rx_off = ws->rx_len = 0;

    if (op == 0x9) { /* ping */
        ws_send_frame(ws, 0xA, payload, (size_t)plen, 2000);
        free(payload);
        *opcode = 0x9;
        return 1;
    }
    if (op == 0xA) { free(payload); *opcode = 0xA; return 1; }
    if (op == 0x8) {
        ws_seterr(ws, "peer closed websocket");
        free(payload);
        return -1;
    }
    if (op == 0x0) {
        /* continuation */
        if (ws->frag_len + (size_t)plen + 1 > ws->frag_cap) {
            size_t nc = ws->frag_cap ? ws->frag_cap * 2 : 65536;
            while (nc < ws->frag_len + (size_t)plen + 1) nc *= 2;
            unsigned char *np = realloc(ws->frag, nc);
            if (!np) { free(payload); ws_seterr(ws, "oom"); return -1; }
            ws->frag = np; ws->frag_cap = nc;
        }
        memcpy(ws->frag + ws->frag_len, payload, (size_t)plen);
        ws->frag_len += (size_t)plen;
        free(payload);
        if (fin) {
            unsigned char *msg = malloc(ws->frag_len + 1);
            if (!msg) { ws_seterr(ws, "oom"); return -1; }
            memcpy(msg, ws->frag, ws->frag_len);
            msg[ws->frag_len] = '\0';
            *out = msg;
            *out_len = ws->frag_len;
            *opcode = ws->frag_opcode ? ws->frag_opcode : 0x2;
            ws->frag_len = 0;
            ws->frag_opcode = 0;
        }
        return 1;
    }
    if (op == 0x1 || op == 0x2) {
        if (!fin) {
            ws->frag_len = 0;
            ws->frag_opcode = op;
            if ((size_t)plen + 1 > ws->frag_cap) {
                unsigned char *np = realloc(ws->frag, (size_t)plen + 1);
                if (!np) { free(payload); ws_seterr(ws, "oom"); return -1; }
                ws->frag = np; ws->frag_cap = (size_t)plen + 1;
            }
            memcpy(ws->frag, payload, (size_t)plen);
            ws->frag_len = (size_t)plen;
            free(payload);
            *opcode = op;
            return 1;
        }
        *out = payload;
        *out_len = (size_t)plen;
        *opcode = op;
        return 1;
    }
    free(payload);
    *opcode = op;
    return 1;
}

int ws_recv_message(WsClient *ws, unsigned char **data, size_t *len, int *opcode, int timeout_ms) {
    *data = NULL; *len = 0; *opcode = 0;
    if (!ws->connected || !ws->ssl) { ws_seterr(ws, "not connected"); return -1; }
    uint64_t deadline = mono_ns() + (uint64_t)timeout_ms * 1000000ULL;
    for (;;) {
        unsigned char *msg = NULL; size_t mlen = 0; int op = 0;
        int r = ws_parse_frame(ws, &msg, &mlen, &op);
        if (r < 0) return -1;
        if (r > 0) {
            if (op == 0x9 || op == 0xA) continue;
            if (msg) { *data = msg; *len = mlen; *opcode = op; return 1; }
            continue;
        }
        uint64_t now = mono_ns();
        if (now >= deadline) return 0;
        int rem = (int)((deadline - now) / 1000000ULL);
        if (rem > 1000) rem = 1000;
        int rr = ws_read_more(ws, rem);
        if (rr < 0) return -1;
        /* rr == 0 (timeout chunk) loops until overall deadline */
    }
}
