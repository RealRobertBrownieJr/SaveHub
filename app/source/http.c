#include "http.h"
#include "common.h"
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>
#include <arpa/inet.h>

static HttpProgressFn g_upload_progress = NULL;

void http_set_upload_progress(HttpProgressFn fn) { g_upload_progress = fn; }

typedef struct {
    char host[128];
    int port;
    char base[192];
} Url;

static int parse_url(const char* url, Url* u)
{
    memset(u, 0, sizeof *u);
    const char* p = url;
    if (!strncmp(p, "http://", 7)) p += 7;
    else if (!strncmp(p, "https://", 8)) {
        /* HTTPS transport not yet wired in this build */
        return -2;
    } else return -1;
    const char* slash = strchr(p, '/');
    const char* colon = strchr(p, ':');
    if (colon && (!slash || colon < slash)) {
        size_t hl = (size_t)(colon - p);
        if (hl >= sizeof u->host) return -1;
        memcpy(u->host, p, hl); u->host[hl] = 0;
        u->port = atoi(colon + 1);
    } else {
        size_t hl = slash ? (size_t)(slash - p) : strlen(p);
        if (hl >= sizeof u->host) return -1;
        memcpy(u->host, p, hl); u->host[hl] = 0;
        u->port = 80;
    }
    if (slash) {
        sh_strcpy(u->base, sizeof u->base, slash);
        size_t l = strlen(u->base);
        while (l > 0 && u->base[l - 1] == '/') u->base[--l] = 0;
    }
    if (u->port <= 0 || u->port > 65535) return -1;
    return 0;
}

static int connect_server(int* sock_out)
{
    Url u;
    if (parse_url(g_cfg.server, &u) != 0) return -1;
    char port[8];
    snprintf(port, sizeof port, "%d", u.port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo(u.host, port, &hints, &res);
    if (rc != 0 || !res) return -2;
    int s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s < 0) { freeaddrinfo(res); return -3; }
    struct timeval tv;
    tv.tv_sec = 20; tv.tv_usec = 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(s, res->ai_addr, res->ai_addrlen) != 0) {
        int e = errno;
        close(s);
        freeaddrinfo(res);
        (void)e;
        return -4;
    }
    freeaddrinfo(res);
    *sock_out = s;
    return 0;
}

static int send_all(int s, const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    while (len > 0) {
        ssize_t n = send(s, p, len, 0);
        if (n <= 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

typedef struct {
    int sock;
    uint8_t buf[8192];
    size_t pos, len;
    bool eof;
} SockReader;

static int sr_fill(SockReader* r)
{
    if (r->pos < r->len) return 1;
    if (r->eof) return 0;
    ssize_t n = recv(r->sock, r->buf, sizeof r->buf, 0);
    if (n < 0) sh_log("http recv error errno=%d", errno);
    if (n <= 0) { r->eof = true; r->pos = r->len = 0; return 0; }
    r->pos = 0;
    r->len = (size_t)n;
    return 1;
}

static int sr_read(SockReader* r, void* dst, size_t want)
{
    uint8_t* out = (uint8_t*)dst;
    size_t got = 0;
    while (got < want) {
        if (!sr_fill(r)) break;
        size_t avail = r->len - r->pos;
        size_t take = avail < want - got ? avail : want - got;
        memcpy(out + got, r->buf + r->pos, take);
        r->pos += take;
        got += take;
    }
    return (int)got;
}

/* Reads one line including newline; returns length (without CRLF) or -1. */
static int sr_line(SockReader* r, char* out, size_t cap)
{
    size_t o = 0;
    for (;;) {
        if (!sr_fill(r)) break;
        char c = (char)r->buf[r->pos++];
        if (c == '\n') break;
        if (o + 1 < cap) out[o++] = c;
    }
    out[o] = 0;
    while (o > 0 && out[o - 1] == '\r') out[--o] = 0;
    return (int)o;
}

static int build_and_send(const char* method, const char* path, bool auth,
                          const char* content_type, size_t content_len,
                          const uint8_t* body, size_t body_len,
                          const char* body_file, const char* sha256_header,
                          int* sock_out)
{
    Url u;
    if (parse_url(g_cfg.server, &u) != 0) return -1;
    int s = -1;
    int rc = connect_server(&s);
    if (rc != 0) return rc;
    char url[400];
    if (path[0] == '/') snprintf(url, sizeof url, "%s%s", u.base, path);
    else snprintf(url, sizeof url, "%s/%s", u.base, path);
    char hdr[1024];
    int n = snprintf(hdr, sizeof hdr,
        "%s %s HTTP/1.1\r\nHost: %s:%d\r\nUser-Agent: SaveHub/%s\r\nConnection: close\r\nAccept: application/json\r\n",
        method, url, u.host, u.port, SH_VERSION);
    if (auth && g_cfg.token[0]) {
        n += snprintf(hdr + n, sizeof hdr - (size_t)n, "Authorization: Bearer %s\r\n", g_cfg.token);
    }
    if (content_type && content_type[0]) {
        n += snprintf(hdr + n, sizeof hdr - (size_t)n, "Content-Type: %s\r\n", content_type);
    }
    if (body || body_file) {
        n += snprintf(hdr + n, sizeof hdr - (size_t)n, "Content-Length: %zu\r\n", content_len);
    }
    if (sha256_header && sha256_header[0]) {
        n += snprintf(hdr + n, sizeof hdr - (size_t)n, "X-Archive-Sha256: %s\r\n", sha256_header);
    }
    n += snprintf(hdr + n, sizeof hdr - (size_t)n, "\r\n");
    if (send_all(s, hdr, (size_t)n) != 0) { close(s); return -5; }
    if (body && body_len > 0) {
        if (send_all(s, body, body_len) != 0) { close(s); return -5; }
    } else if (body_file) {
        FILE* f = fopen(body_file, "rb");
        if (!f) { close(s); return -6; }
        uint8_t buf[64 * 1024];
        size_t got;
        uint64_t sent = 0;
        if (g_upload_progress) g_upload_progress(0, content_len);
        while ((got = fread(buf, 1, sizeof buf, f)) > 0) {
            if (send_all(s, buf, got) != 0) { fclose(f); close(s); return -5; }
            sent += got;
            if (g_upload_progress) g_upload_progress(sent, content_len);
        }
        fclose(f);
    }
    *sock_out = s;
    return 0;
}

/* Reads response headers; returns HTTP status or negative. Parses Content-Length into *cl (or -1). */
static int read_headers(SockReader* r, long long* cl)
{
    char line[1024];
    int len = sr_line(r, line, sizeof line);
    if (len <= 0) { sh_log("http read_headers: empty status line len=%d errno=%d", len, errno); return -1; }
    int status = 0;
    if (sscanf(line, "HTTP/%*s %d", &status) != 1) { sh_log("http read_headers: bad status line [%.120s]", line); return -1; }
    *cl = -1;
    for (;;) {
        len = sr_line(r, line, sizeof line);
        if (len <= 0) break;
        if (!strncasecmp(line, "Content-Length:", 15)) *cl = strtoll(line + 15, NULL, 10);
    }
    return status;
}

int http_request(const char* method, const char* path, bool auth,
                 const char* content_type, const uint8_t* body, size_t body_len,
                 const char* body_file, const char* sha256_header,
                 int* status_out, char** resp_out, size_t* resp_len_out, size_t resp_cap)
{
    if (resp_out) *resp_out = NULL;
    if (resp_len_out) *resp_len_out = 0;
    int s = -1;
    size_t clen = body_len;
    if (body_file) {
        struct stat st_dummy;
        (void)st_dummy;
        FILE* f = fopen(body_file, "rb");
        if (!f) return -6;
        fseek(f, 0, SEEK_END);
        clen = (size_t)ftell(f);
        fseek(f, 0, SEEK_SET);
        fclose(f);
    }
    int rc = build_and_send(method, path, auth, content_type, clen, body, body_len, body_file, sha256_header, &s);
    if (rc != 0) return rc;
    SockReader r;
    memset(&r, 0, sizeof r);
    r.sock = s;
    long long cl = -1;
    int status = read_headers(&r, &cl);
    if (status < 0) { close(s); return -7; }
    if (status_out) *status_out = status;
    if (!resp_out) { close(s); return 0; }
    size_t cap = resp_cap ? resp_cap : (4 * 1024 * 1024);
    char* buf = (char*)malloc(cap + 1);
    if (!buf) { close(s); return -8; }
    size_t total = 0;
    if (cl >= 0) {
        while (total < (size_t)cl && total < cap) {
            int n = sr_read(&r, buf + total, (size_t)cl - total < cap - total ? (size_t)cl - total : cap - total);
            if (n <= 0) break;
            total += (size_t)n;
        }
    } else {
        for (;;) {
            if (!sr_fill(&r)) break;
            size_t avail = r.len - r.pos;
            if (total + avail > cap) avail = cap - total;
            if (avail) memcpy(buf + total, r.buf + r.pos, avail);
            r.pos += avail;
            total += avail;
            if (total >= cap) break;
        }
    }
    buf[total] = 0;
    close(s);
    *resp_out = buf;
    if (resp_len_out) *resp_len_out = total;
    return 0;
}

int http_get(const char* path, bool auth, char** resp_out, int* status_out)
{
    return http_request("GET", path, auth, NULL, NULL, 0, NULL, NULL, status_out, resp_out, NULL, 0);
}

int http_post_json(const char* path, bool auth, const char* json, char** resp_out, int* status_out)
{
    return http_request("POST", path, auth, "application/json", (const uint8_t*)json, strlen(json), NULL, NULL,
                        status_out, resp_out, NULL, 0);
}

int http_put_bytes(const char* path, bool auth, const char* content_type,
                   const uint8_t* body, size_t len, const char* sha256_header,
                   char** resp_out, int* status_out)
{
    return http_request("PUT", path, auth, content_type, body, len, NULL, sha256_header, status_out, resp_out, NULL, 0);
}

int http_download(const char* path, const char* dest_path, HttpProgressFn fn, int* status_out)
{
    int s = -1;
    int rc = build_and_send("GET", path, true, NULL, 0, NULL, 0, NULL, NULL, &s);
    if (rc != 0) return rc;
    SockReader r;
    memset(&r, 0, sizeof r);
    r.sock = s;
    long long cl = -1;
    int status = read_headers(&r, &cl);
    if (status < 0) { close(s); return -7; }
    if (status_out) *status_out = status;
    if (status != 200) {
        /* drain small error body */
        close(s);
        return 0;
    }
    char parent[512];
    sh_strcpy(parent, sizeof parent, dest_path);
    char* slash = strrchr(parent, '/');
    if (slash) { *slash = 0; if (parent[0]) sh_mkdir_p(parent); }
    FILE* f = fopen(dest_path, "wb");
    if (!f) { close(s); return -8; }
    uint64_t cur = 0;
    uint64_t total = cl >= 0 ? (uint64_t)cl : 0;
    for (;;) {
        if (!sr_fill(&r)) break;
        size_t avail = r.len - r.pos;
        if (avail && fwrite(r.buf + r.pos, 1, avail, f) != avail) { fclose(f); close(s); return -9; }
        r.pos += avail;
        cur += avail;
        if (fn) fn(cur, total);
        if (cl >= 0 && cur >= (uint64_t)cl) break;
    }
    fclose(f);
    close(s);
    if (cl >= 0 && cur != (uint64_t)cl) return -10;
    return 0;
}
