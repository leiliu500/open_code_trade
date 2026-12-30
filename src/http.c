#include "http.h"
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
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/ssl.h>
#include <openssl/err.h>

static void http_seterr(HttpResponse *r, const char *fmt, ...) {
    if (!r) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->error, sizeof(r->error), fmt, ap);
    va_end(ap);
}

static int hpoll(int fd, short ev, int timeout_ms) {
    struct pollfd p = { .fd = fd, .events = ev, .revents = 0 };
    int r;
    do { r = poll(&p, 1, timeout_ms); } while (r < 0 && errno == EINTR);
    if (r <= 0) return r;
    if (p.revents & (POLLERR | POLLNVAL)) return -1;
    return 1;
}

static int hwrite_all(SSL *ssl, int fd, const unsigned char *buf, size_t len, uint64_t deadline) {
    size_t off = 0;
    while (off < len) {
        int n = SSL_write(ssl, buf + off, (int)(len - off));
        if (n > 0) { off += (size_t)n; continue; }
        int e = SSL_get_error(ssl, n);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
            uint64_t now = mono_ns();
            if (now >= deadline) return -1;
            int rem = (int)((deadline - now) / 1000000ULL);
            if (rem > 500) rem = 500;
            if (hpoll(fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, rem) < 0) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

static int parse_https_url(const char *url, char *host, size_t hcap, char *port, size_t pcap, char *path, size_t pathcap) {
    const char *p = NULL;
    if (strncmp(url, "https://", 8) == 0) p = url + 8;
    else if (strncmp(url, "http://", 7) == 0) p = url + 7;
    else return -1;
    const char *slash = strchr(p, '/');
    const char *hend = slash ? slash : p + strlen(p);
    const char *colon = memchr(p, ':', (size_t)(hend - p));
    size_t hl = colon ? (size_t)(colon - p) : (size_t)(hend - p);
    if (hl == 0 || hl >= hcap) return -1;
    memcpy(host, p, hl); host[hl] = '\0';
    if (colon) {
        size_t pl = (size_t)(hend - colon - 1);
        if (pl == 0 || pl >= pcap) return -1;
        memcpy(port, colon + 1, pl); port[pl] = '\0';
    } else snprintf(port, pcap, "443");
    if (slash) snprintf(path, pathcap, "%s", slash);
    else snprintf(path, pathcap, "/");
    return 0;
}

static int decode_chunked(const char *in, size_t inlen, char **out, size_t *outlen) {
    StrBuf sb;
    sb_init(&sb);
    size_t pos = 0;
    while (pos < inlen) {
        size_t line_end = pos;
        while (line_end + 1 < inlen && !(in[line_end] == '\r' && in[line_end + 1] == '\n')) line_end++;
        if (line_end + 1 >= inlen) break;
        char hexbuf[32];
        size_t ll = line_end - pos;
        if (ll >= sizeof(hexbuf)) ll = sizeof(hexbuf) - 1;
        memcpy(hexbuf, in + pos, ll); hexbuf[ll] = '\0';
        char *semi = strchr(hexbuf, ';'); if (semi) *semi = '\0';
        unsigned long n = strtoul(hexbuf, NULL, 16);
        pos = line_end + 2;
        if (n == 0) break;
        if (pos + n > inlen) n = inlen - pos;
        sb_appendn(&sb, in + pos, n);
        pos += n;
        if (pos + 1 < inlen && in[pos] == '\r' && in[pos + 1] == '\n') pos += 2;
    }
    *out = sb.data ? sb.data : strdup("");
    *outlen = sb.len;
    return 0;
}

int http_request(const char *method, const char *url, const char *headers,
                 const char *body, int timeout_s, HttpResponse *resp) {
    memset(resp, 0, sizeof(*resp));
    resp->status = -1;
    if (strncmp(url, "https://", 8) != 0) {
        http_seterr(resp, "only https supported");
        return -1;
    }
    char host[160], port[8], path[1024];
    if (parse_https_url(url, host, sizeof(host), port, sizeof(port), path, sizeof(path)) != 0) {
        http_seterr(resp, "bad url");
        return -1;
    }
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int gai = getaddrinfo(host, port, &hints, &res);
    if (gai != 0) { http_seterr(resp, "dns %s: %s", host, gai_strerror(gai)); return -1; }
    uint64_t deadline = mono_ns() + (uint64_t)timeout_s * 1000000000ULL;
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s < 0) continue;
        int fl = fcntl(s, F_GETFL, 0);
        fcntl(s, F_SETFL, fl | O_NONBLOCK);
        int r = connect(s, ai->ai_addr, ai->ai_addrlen);
        if (r < 0 && errno == EINPROGRESS) {
            int rem = (int)((deadline - mono_ns()) / 1000000ULL);
            if (rem <= 0) rem = 1;
            int pr = hpoll(s, POLLOUT, rem > 10000 ? 10000 : rem);
            if (pr > 0) {
                int soerr = 0; socklen_t sl = sizeof(soerr);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0) r = 0;
                else { errno = soerr; r = -1; }
            } else r = -1;
        }
        if (r == 0) { int one = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)); fd = s; break; }
        close(s);
    }
    freeaddrinfo(res);
    if (fd < 0) { http_seterr(resp, "connect %s:%s failed: %s", host, port, strerror(errno)); return -1; }

    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) { http_seterr(resp, "SSL_CTX_new failed"); close(fd); return -1; }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
    SSL_CTX_set_default_verify_paths(ctx);
    const char *caps[] = {"/etc/ssl/cert.pem", "/usr/local/etc/openssl@3/cert.pem", NULL};
    for (int i = 0; caps[i]; i++) if (access(caps[i], R_OK) == 0) SSL_CTX_load_verify_locations(ctx, caps[i], NULL);
    SSL *ssl = SSL_new(ctx);
    SSL_set_fd(ssl, fd);
    SSL_set_tlsext_host_name(ssl, host);
    SSL_set1_host(ssl, host);
    SSL_set_connect_state(ssl);
    int ok = 0;
    for (;;) {
        int r = SSL_connect(ssl);
        if (r == 1) { ok = 1; break; }
        int e = SSL_get_error(ssl, r);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
            uint64_t now = mono_ns();
            if (now >= deadline) break;
            int rem = (int)((deadline - now) / 1000000ULL);
            if (rem > 1000) rem = 1000;
            if (hpoll(fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, rem) < 0) break;
            continue;
        }
        unsigned long ec = ERR_get_error();
        http_seterr(resp, "tls: %s", ec ? ERR_error_string(ec, NULL) : "handshake failed");
        break;
    }
    if (!ok) {
        if (!resp->error[0]) http_seterr(resp, "tls handshake timeout/failed");
        SSL_free(ssl); SSL_CTX_free(ctx); close(fd);
        return -1;
    }

    StrBuf req;
    sb_init(&req);
    const char *m = method ? method : "GET";
    sb_printf(&req, "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: KESTREL/1.0\r\nAccept: application/json\r\nConnection: close\r\n", m, path, host);
    if (headers && *headers) sb_append(&req, headers);
    size_t blen = body ? strlen(body) : 0;
    if (body) sb_printf(&req, "Content-Length: %zu\r\n", blen);
    sb_append(&req, "\r\n");
    if (body) sb_appendn(&req, body, blen);
    if (hwrite_all(ssl, fd, (const unsigned char *)req.data, req.len, deadline) != 0) {
        http_seterr(resp, "write failed");
        sb_free(&req); SSL_free(ssl); SSL_CTX_free(ctx); close(fd);
        return -1;
    }
    sb_free(&req);

    StrBuf raw;
    sb_init(&raw);
    unsigned char tmp[32768];
    for (;;) {
        int n = SSL_read(ssl, tmp, sizeof(tmp));
        if (n > 0) {
            sb_appendn(&raw, (const char *)tmp, (size_t)n);
            /* Stop once we have a full response with content-length (keep simple) */
            if (raw.len > 4) {
                char *hdr_end = strstr(raw.data, "\r\n\r\n");
                if (hdr_end) {
                    size_t header_len = (size_t)(hdr_end - raw.data) + 4;
                    int has_cl = 0, chunked = 0;
                    char *clp = strcasestr(raw.data, "\r\ncontent-length:");
                    if (clp && (size_t)(clp - raw.data) < header_len) {
                        long cl = strtol(clp + 17, NULL, 10);
                        if (cl >= 0 && raw.len >= header_len + (size_t)cl) { has_cl = 1; }
                    }
                    if (strcasestr(raw.data, "transfer-encoding: chunked") && (size_t)(strcasestr(raw.data, "transfer-encoding: chunked") - raw.data) < header_len) chunked = 1;
                    if (has_cl) break;
                    (void)chunked;
                }
            }
            continue;
        }
        int e = SSL_get_error(ssl, n);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
            uint64_t now = mono_ns();
            if (now >= deadline) { http_seterr(resp, "response timeout"); break; }
            int rem = (int)((deadline - now) / 1000000ULL);
            if (rem > 1000) rem = 1000;
            if (hpoll(fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, rem) < 0) { http_seterr(resp, "poll failed"); break; }
            continue;
        }
        if (e == SSL_ERROR_ZERO_RETURN || (e == SSL_ERROR_SYSCALL && n == 0)) break;
        if (e == SSL_ERROR_SYSCALL) break;
        break;
    }
    SSL_free(ssl); SSL_CTX_free(ctx); close(fd);

    if (raw.len == 0) {
        if (!resp->error[0]) http_seterr(resp, "empty response");
        sb_free(&raw);
        return -1;
    }
    char *hdr_end = strstr(raw.data, "\r\n\r\n");
    if (!hdr_end) { http_seterr(resp, "malformed response"); sb_free(&raw); return -1; }
    size_t header_len = (size_t)(hdr_end - raw.data) + 4;
    char *line_end = strstr(raw.data, "\r\n");
    if (line_end) {
        *line_end = '\0';
        char *sp = strchr(raw.data, ' ');
        if (sp) resp->status = atoi(sp + 1);
        *line_end = '\r';
    }
    int chunked = 0;
    char *te = strcasestr(raw.data, "\r\ntransfer-encoding:");
    if (te && (size_t)(te - raw.data) < header_len && strcasestr(te, "chunked")) chunked = 1;
    size_t body_off = header_len;
    if (chunked) {
        decode_chunked(raw.data + body_off, raw.len - body_off, &resp->body, &resp->len);
    } else {
        size_t bl = raw.len - body_off;
        resp->body = malloc(bl + 1);
        if (!resp->body) { sb_free(&raw); return -1; }
        memcpy(resp->body, raw.data + body_off, bl);
        resp->body[bl] = '\0';
        resp->len = bl;
    }
    sb_free(&raw);
    if (resp->status < 0) { http_seterr(resp, "no status"); return -1; }
    return 0;
}

void http_response_free(HttpResponse *resp) {
    if (!resp) return;
    free(resp->body);
    resp->body = NULL;
    resp->len = 0;
}
