#include "http.h"
#include "common.h"
#include <switch.h>
#include <switch/runtime/devices/socket.h>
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
    bool tls;
    char base[192];
} Url;

static int parse_url(const char* url, Url* u)
{
    memset(u, 0, sizeof *u);
    const char* p = url;
    if (!strncmp(p, "http://", 7)) p += 7;
    else if (!strncmp(p, "https://", 8)) { p += 8; u->tls = true; }
    else return -1;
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
        u->port = u->tls ? 443 : 80;
    }
    if (slash) {
        sh_strcpy(u->base, sizeof u->base, slash);
        size_t l = strlen(u->base);
        while (l > 0 && u->base[l - 1] == '/') u->base[--l] = 0;
    }
    if (u->port <= 0 || u->port > 65535) return -1;
    return 0;
}

typedef struct {
    int sock;          /* original socket */
    int ssl_fd;        /* descriptor returned by sslConnectionSetSocketDescriptor, -1 if none */
    bool tls;
    SslContext ctx;
    SslConnection conn;
} Conn;

static void conn_close(Conn* c)
{
    if (c->tls) {
        /* Must close the duplicate descriptor returned by SetSocketDescriptor
           before sslConnectionClose. */
        if (c->ssl_fd >= 0) { close(c->ssl_fd); c->ssl_fd = -1; }
        sslConnectionClose(&c->conn);
        sslContextClose(&c->ctx);
        c->tls = false;
    }
    if (c->sock >= 0) { close(c->sock); c->sock = -1; }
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

/* Opens a connection to the configured server, performing TLS handshake when using https://. */
static int conn_open(Conn* c)
{
    memset(c, 0, sizeof *c);
    c->sock = -1;
    c->ssl_fd = -1;
    Url u;
    if (parse_url(g_cfg.server, &u) != 0) return -1;
    int s = -1;
    int rc = connect_server(&s);
    if (rc != 0) return rc;
    c->sock = s;
    if (u.tls) {
        Result r = sslCreateContext(&c->ctx, SslVersion_TlsV12 | SslVersion_TlsV13);
        if (R_FAILED(r)) {
            sh_log("https sslCreateContext failed 0x%x", r);
            conn_close(c);
            return -11;
        }
        r = sslContextCreateConnection(&c->ctx, &c->conn);
        if (R_FAILED(r)) {
            sh_log("https sslContextCreateConnection failed 0x%x", r);
            conn_close(c);
            return -11;
        }
        c->tls = true;
        int ssl_fd = socketSslConnectionSetSocketDescriptor(&c->conn, s);
        c->ssl_fd = ssl_fd;
        if (ssl_fd < 0) {
            sh_log("https sslConnectionSetSocketDescriptor failed errno=%d result=0x%x", errno, socketGetLastResult());
            conn_close(c);
            return -11;
        }
        r = sslConnectionSetHostName(&c->conn, u.host, (u32)strlen(u.host));
        if (R_FAILED(r)) {
            sh_log("https sslConnectionSetHostName failed 0x%x", r);
            conn_close(c);
            return -11;
        }
        r = sslConnectionSetVerifyOption(&c->conn, SslVerifyOption_PeerCa | SslVerifyOption_HostName | SslVerifyOption_DateCheck);
        if (R_FAILED(r)) {
            sh_log("https sslConnectionSetVerifyOption failed 0x%x", r);
            conn_close(c);
            return -11;
        }
        r = sslConnectionSetIoMode(&c->conn, SslIoMode_Blocking);
        if (R_FAILED(r)) {
            sh_log("https sslConnectionSetIoMode failed 0x%x", r);
            conn_close(c);
            return -11;
        }
        u32 out_size = 0, total_certs = 0;
        r = sslConnectionDoHandshake(&c->conn, &out_size, &total_certs, NULL, 0);
        if (R_FAILED(r)) {
            sh_log("https handshake failed 0x%x host=%s", r, u.host);
            conn_close(c);
            return -12;
        }
        sh_log("https handshake ok host=%s", u.host);
    }
    return 0;
}

static int send_all(Conn* c, const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    while (len > 0) {
        ssize_t n;
        if (c->tls) {
            u32 chunk = len > 0x10000 ? 0x10000 : (u32)len;
            u32 wrote = 0;
            Result r = sslConnectionWrite(&c->conn, p, chunk, &wrote);
            if (R_FAILED(r) || wrote == 0) return -1;
            n = (ssize_t)wrote;
        } else {
            n = send(c->sock, p, len, 0);
            if (n <= 0) return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

typedef struct {
    Conn* c;
    uint8_t buf[8192];
    size_t pos, len;
    bool eof;
} SockReader;

static int sr_fill(SockReader* r)
{
    if (r->pos < r->len) return 1;
    if (r->eof) return 0;
    ssize_t n;
    if (r->c->tls) {
        u32 got = 0;
        Result res = sslConnectionRead(&r->c->conn, r->buf, (u32)sizeof r->buf, &got);
        if (R_FAILED(res)) { sh_log("https read failed 0x%x", res); got = 0; }
        n = (ssize_t)got;
    } else {
        n = recv(r->c->sock, r->buf, sizeof r->buf, 0);
    }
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
                          Conn* conn)
{
    Url u;
    if (parse_url(g_cfg.server, &u) != 0) return -1;
    int rc = conn_open(conn);
    if (rc != 0) return rc;
    char url[400];
    if (path[0] == '/') snprintf(url, sizeof url, "%s%s", u.base, path);
    else snprintf(url, sizeof url, "%s/%s", u.base, path);
    char hdr[1024];
    int n = snprintf(hdr, sizeof hdr,
        "%s %s HTTP/1.1\r\nHost: %s%s\r\nUser-Agent: SaveHub/%s\r\nConnection: close\r\nAccept: application/json\r\n",
        method, url, u.host, (u.tls && u.port == 443) || (!u.tls && u.port == 80) ? "" : "", SH_VERSION);
    /* include non-default port in Host header */
    if ((u.tls && u.port != 443) || (!u.tls && u.port != 80)) {
        n = snprintf(hdr, sizeof hdr,
            "%s %s HTTP/1.1\r\nHost: %s:%d\r\nUser-Agent: SaveHub/%s\r\nConnection: close\r\nAccept: application/json\r\n",
            method, url, u.host, u.port, SH_VERSION);
    }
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
    if (send_all(conn, hdr, (size_t)n) != 0) { conn_close(conn); return -5; }
    if (body && body_len > 0) {
        if (send_all(conn, body, body_len) != 0) { conn_close(conn); return -5; }
    } else if (body_file) {
        FILE* f = fopen(body_file, "rb");
        if (!f) { conn_close(conn); return -6; }
        uint8_t buf[64 * 1024];
        size_t got;
        uint64_t sent = 0;
        if (g_upload_progress) g_upload_progress(0, content_len);
        while ((got = fread(buf, 1, sizeof buf, f)) > 0) {
            if (send_all(conn, buf, got) != 0) { fclose(f); conn_close(conn); return -5; }
            sent += got;
            if (g_upload_progress) g_upload_progress(sent, content_len);
        }
        fclose(f);
    }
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
    Conn conn;
    memset(&conn, 0, sizeof conn);
    conn.sock = -1; conn.ssl_fd = -1;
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
    int rc = build_and_send(method, path, auth, content_type, clen, body, body_len, body_file, sha256_header, &conn);
    if (rc != 0) return rc;
    SockReader r;
    memset(&r, 0, sizeof r);
    r.c = &conn;
    long long cl = -1;
    int status = read_headers(&r, &cl);
    if (status < 0) { conn_close(&conn); return -7; }
    if (status_out) *status_out = status;
    if (!resp_out) { conn_close(&conn); return 0; }
    size_t cap = resp_cap ? resp_cap : (4 * 1024 * 1024);
    char* buf = (char*)malloc(cap + 1);
    if (!buf) { conn_close(&conn); return -8; }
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
    conn_close(&conn);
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
    Conn conn;
    memset(&conn, 0, sizeof conn);
    conn.sock = -1; conn.ssl_fd = -1;
    int rc = build_and_send("GET", path, true, NULL, 0, NULL, 0, NULL, NULL, &conn);
    if (rc != 0) return rc;
    SockReader r;
    memset(&r, 0, sizeof r);
    r.c = &conn;
    long long cl = -1;
    int status = read_headers(&r, &cl);
    if (status < 0) { conn_close(&conn); return -7; }
    if (status_out) *status_out = status;
    if (status != 200) {
        /* drain small error body */
        conn_close(&conn);
        return 0;
    }
    char parent[512];
    sh_strcpy(parent, sizeof parent, dest_path);
    char* slash = strrchr(parent, '/');
    if (slash) { *slash = 0; if (parent[0]) sh_mkdir_p(parent); }
    FILE* f = fopen(dest_path, "wb");
    if (!f) { conn_close(&conn); return -8; }
    uint64_t cur = 0;
    uint64_t total = cl >= 0 ? (uint64_t)cl : 0;
    for (;;) {
        if (!sr_fill(&r)) break;
        size_t avail = r.len - r.pos;
        if (avail && fwrite(r.buf + r.pos, 1, avail, f) != avail) { fclose(f); conn_close(&conn); return -9; }
        r.pos += avail;
        cur += avail;
        if (fn) fn(cur, total);
        if (cl >= 0 && cur >= (uint64_t)cl) break;
    }
    fclose(f);
    conn_close(&conn);
    if (cl >= 0 && cur != (uint64_t)cl) return -10;
    return 0;
}
