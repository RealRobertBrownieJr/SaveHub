#include "webui.h"
#include "common.h"
#include "savefs.h"
#include "ziputil.h"
#include <switch.h>
#include <switch/runtime/devices/socket.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define WEBUI_PORT 42069
#define WEBUI_MAX_UPLOAD (512ULL * 1024 * 1024)
#define WEBUI_JSON_CAP (128 * 1024)

static int g_listen = -1;

static bool send_all(int fd, const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    while (len > 0) {
        ssize_t n = send(fd, p, len, 0);
        if (n <= 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static void send_header(int fd, int code, const char* reason, const char* ctype,
                        size_t content_len, const char* extra)
{
    char hdr[512];
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Connection: close\r\nCache-Control: no-store\r\n%s\r\n",
                     code, reason, ctype, content_len, extra ? extra : "");
    if (n > 0) send_all(fd, hdr, (size_t)n);
}

static void send_text(int fd, int code, const char* reason, const char* ctype, const char* body)
{
    send_header(fd, code, reason, ctype, strlen(body), NULL);
    send_all(fd, body, strlen(body));
}

static void send_err(int fd, int code, const char* reason, const char* msg)
{
    char body[512];
    snprintf(body, sizeof body, "{\"ok\":false,\"error\":\"%s\"}", msg);
    send_text(fd, code, reason, "application/json", body);
}

static bool query_param(const char* target, const char* key, char* out, size_t cap)
{
    const char* q = strchr(target, '?');
    if (!q) return false;
    q++;
    size_t kl = strlen(key);
    while (*q) {
        const char* end = strchr(q, '&');
        if (!end) end = q + strlen(q);
        if ((size_t)(end - q) > kl && !strncmp(q, key, kl) && q[kl] == '=') {
            const char* v = q + kl + 1;
            size_t o = 0;
            while (v < end && o + 1 < cap) {
                char c = *v++;
                if (c == '+') c = ' ';
                else if (c == '%' && v + 1 < end) {
                    int hi = isxdigit((unsigned char)v[0]) ? (isdigit((unsigned char)v[0]) ? v[0] - '0' : tolower((unsigned char)v[0]) - 'a' + 10) : -1;
                    int lo = isxdigit((unsigned char)v[1]) ? (isdigit((unsigned char)v[1]) ? v[1] - '0' : tolower((unsigned char)v[1]) - 'a' + 10) : -1;
                    if (hi >= 0 && lo >= 0) { c = (char)((hi << 4) | lo); v += 2; }
                }
                out[o++] = c;
            }
            out[o] = 0;
            return o > 0;
        }
        q = *end ? end + 1 : end;
    }
    return false;
}

static bool path_is_backup(const char* path)
{
    if (!path || !path[0]) return false;
    if (strstr(path, "..") || strchr(path, '\\')) return false;
    bool ok = !strncmp(path, SH_BACKUPS "/", strlen(SH_BACKUPS) + 1) ||
              !strncmp(path, SH_CP_BACKUPS "/", strlen(SH_CP_BACKUPS) + 1);
    if (!ok) return false;
    return sh_dir_exists(path);
}

static void json_append(char* buf, size_t cap, size_t* len, const char* s)
{
    if (*len >= cap - 1) return;
    size_t sl = strlen(s);
    if (*len + sl >= cap) sl = cap - 1 - *len;
    memcpy(buf + *len, s, sl);
    *len += sl;
    buf[*len] = 0;
}

static void tid_from_name(const char* folder, char* out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = 0;
    const char* p = folder;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    for (int i = 0; i < 16; i++) {
        if (!isxdigit((unsigned char)p[i])) return;
    }
    if (p[16] && p[16] != ' ' && p[16] != '-' && p[16] != '_') return;
    snprintf(out, cap, "%.16s", p);
    for (char* q = out; *q; q++) *q = (char)tolower((unsigned char)*q);
}

static const char* title_lookup(const TitleEntry* titles, int n, const char* tid)
{
    if (!tid || !tid[0]) return NULL;
    for (int i = 0; i < n; i++) {
        if (!strcasecmp(titles[i].id, tid) && titles[i].name[0]) return titles[i].name;
    }
    return NULL;
}

static void backup_name_for(const TitleEntry* titles, int tn, const char* bpath,
                            const char* tid, const char* fallback, char* out, size_t cap)
{
    const char* nm = title_lookup(titles, tn, tid);
    if (nm && nm[0]) { sh_strcpy(out, cap, nm); return; }
    char mpath[700];
    snprintf(mpath, sizeof mpath, "%s/meta.json", bpath);
    FILE* mf = fopen(mpath, "rb");
    if (mf) {
        char buf[1024];
        size_t n = fread(buf, 1, sizeof buf - 1, mf);
        fclose(mf);
        buf[n] = 0;
        char gn[128] = "";
        if (sh_json_get_str(buf, "game_name", gn, sizeof gn) && gn[0] &&
            (!tid[0] || strcasecmp(gn, tid))) {
            sh_strcpy(out, cap, gn);
            return;
        }
    }
    if (tid[0]) sh_strcpy(out, cap, tid);
    else sh_strcpy(out, cap, fallback);
}

static void scan_root_json(const char* root, const char* source, char* buf, size_t cap, size_t* len, int* count,
                           const TitleEntry* titles, int tn)
{
    DIR* td = opendir(root);
    if (!td) return;
    struct dirent* te;
    while ((te = readdir(td)) != NULL && *count < 200) {
        if (te->d_name[0] == '.') continue;
        char tpath[512];
        snprintf(tpath, sizeof tpath, "%s/%s", root, te->d_name);
        if (!sh_dir_exists(tpath)) continue;
        char tid[20] = "";
        tid_from_name(te->d_name, tid, sizeof tid);
        DIR* bd = opendir(tpath);
        if (!bd) continue;
        struct dirent* be;
        while ((be = readdir(bd)) != NULL && *count < 200) {
            if (be->d_name[0] == '.') continue;
            char bpath[640];
            snprintf(bpath, sizeof bpath, "%s/%s", tpath, be->d_name);
            if (!sh_dir_exists(bpath)) continue;
            int files = 0;
            uint64_t size = savefs_dir_size(bpath, &files);
            if (files == 0) continue;
            struct stat st;
            long long mtime = 0;
            if (stat(bpath, &st) == 0) mtime = (long long)st.st_mtime;
            char game[256];
            backup_name_for(titles, tn, bpath, tid, te->d_name, game, sizeof game);
            char ep[768], eg[1024], en[512], et[64], item[2560];
            sh_json_escape(bpath, ep, sizeof ep);
            sh_json_escape(game, eg, sizeof eg);
            sh_json_escape(be->d_name, en, sizeof en);
            sh_json_escape(tid, et, sizeof et);
            snprintf(item, sizeof item,
                     "%s{\"path\":\"%s\",\"game\":\"%s\",\"name\":\"%s\",\"size\":%llu,"
                     "\"time\":%lld,\"source\":\"%s\",\"tid\":\"%s\"}",
                     *count ? "," : "", ep, eg, en,
                     (unsigned long long)size, mtime, source, et);
            json_append(buf, cap, len, item);
            (*count)++;
        }
        closedir(bd);
    }
    closedir(td);
}

static void handle_backups(int fd)
{
    char* body = (char*)malloc(WEBUI_JSON_CAP);
    if (!body) { send_err(fd, 500, "Internal Server Error", "out of memory"); return; }
    TitleEntry* titles = (TitleEntry*)calloc(200, sizeof(TitleEntry));
    int tn = titles ? savefs_titles(titles, 200) : 0;
    if (tn < 0) tn = 0;
    size_t len = 0;
    body[0] = 0;
    json_append(body, WEBUI_JSON_CAP, &len, "{\"backups\":[");
    int count = 0;
    sh_mkdir_p(SH_BACKUPS);
    scan_root_json(SH_BACKUPS, "SaveHub", body, WEBUI_JSON_CAP, &len, &count, titles, tn);
    scan_root_json(SH_CP_BACKUPS, "Checkpoint", body, WEBUI_JSON_CAP, &len, &count, titles, tn);
    json_append(body, WEBUI_JSON_CAP, &len, "]}");
    send_text(fd, 200, "OK", "application/json", body);
    free(titles);
    free(body);
}

static void sanitize_zip_name(const char* in, char* out, size_t cap)
{
    if (cap == 0) return;
    size_t o = 0;
    for (const char* p = in; p && *p && o + 1 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '.' || c == '_' || c == '-' || c == ' ') out[o++] = (char)c;
        else out[o++] = '_';
    }
    out[o] = 0;
    while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '.')) out[--o] = 0;
    if (!out[0]) sh_strcpy(out, cap, "upload");
    size_t l = strlen(out);
    if (l < 4 || strcasecmp(out + l - 4, ".zip")) {
        if (l + 4 < cap) sh_strcpy(out + l, cap - l, ".zip");
    }
}

static void handle_download(int fd, const char* target)
{
    char path[640] = "";
    if (!query_param(target, "path", path, sizeof path) || !path_is_backup(path)) {
        send_err(fd, 400, "Bad Request", "invalid backup path");
        return;
    }
    sh_mkdir_p(SH_CACHE);
    char tmp[512];
    snprintf(tmp, sizeof tmp, SH_CACHE "/web-download.zip");
    unlink(tmp);
    ZipStats zs;
    if (zip_pack_dir(path, tmp, &zs) != 0) {
        send_err(fd, 500, "Internal Server Error", zs.error[0] ? zs.error : "could not pack backup");
        return;
    }
    struct stat st;
    if (stat(tmp, &st) != 0 || st.st_size <= 0) {
        unlink(tmp);
        send_err(fd, 500, "Internal Server Error", "packed zip missing");
        return;
    }
    FILE* f = fopen(tmp, "rb");
    if (!f) { unlink(tmp); send_err(fd, 500, "Internal Server Error", "cannot open zip"); return; }
    char extra[160];
    snprintf(extra, sizeof extra, "Content-Disposition: attachment; filename=\"savehub-backup.zip\"\r\n");
    send_header(fd, 200, "OK", "application/zip", (size_t)st.st_size, extra);
    char buf[16 * 1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        if (!send_all(fd, buf, n)) break;
    }
    fclose(f);
    unlink(tmp);
}

static bool parse_content_length(const char* hdr, size_t* out)
{
    const char* p = hdr;
    while (p && *p) {
        if (!strncasecmp(p, "Content-Length:", 15)) {
            p += 15;
            while (*p == ' ' || *p == '\t') p++;
            char* end = NULL;
            unsigned long long v = strtoull(p, &end, 10);
            if (end != p) { *out = (size_t)v; return true; }
            return false;
        }
        p = strstr(p, "\r\n");
        if (p) p += 2;
    }
    return false;
}

static void handle_upload(int fd, const char* target, const char* hdr,
                          const uint8_t* pre, size_t prelen, size_t content_len)
{
    if (content_len == 0) { send_err(fd, 400, "Bad Request", "empty upload"); return; }
    if (content_len > WEBUI_MAX_UPLOAD) { send_err(fd, 413, "Payload Too Large", "file too large"); return; }
    char raw[256] = "";
    query_param(target, "name", raw, sizeof raw);
    char base[128];
    sanitize_zip_name(raw[0] ? raw : "upload.zip", base, sizeof base);
    sh_mkdir_p(SH_DOWNLOADS);
    char final_path[512];
    snprintf(final_path, sizeof final_path, SH_DOWNLOADS "/%s", base);
    for (int i = 2; sh_file_exists(final_path) && i < 1000; i++) {
        char stem[128], *dot = strrchr(base, '.');
        if (dot) {
            size_t sl = (size_t)(dot - base);
            if (sl >= sizeof stem) sl = sizeof stem - 1;
            memcpy(stem, base, sl); stem[sl] = 0;
            snprintf(final_path, sizeof final_path, SH_DOWNLOADS "/%s-%d.zip", stem, i);
        } else {
            snprintf(final_path, sizeof final_path, SH_DOWNLOADS "/%s-%d.zip", base, i);
        }
    }
    char part[520];
    snprintf(part, sizeof part, SH_DOWNLOADS "/upload.part");
    unlink(part);
    FILE* f = fopen(part, "wb");
    if (!f) { send_err(fd, 500, "Internal Server Error", "cannot create upload file"); return; }
    bool ok = true;
    if (prelen > content_len) prelen = content_len;
    if (prelen > 0 && fwrite(pre, 1, prelen, f) != prelen) ok = false;
    size_t written = prelen;
    char buf[16 * 1024];
    while (ok && written < content_len) {
        size_t want = content_len - written;
        if (want > sizeof buf) want = sizeof buf;
        ssize_t n = recv(fd, buf, want, 0);
        if (n <= 0) { ok = false; break; }
        if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) { ok = false; break; }
        written += (size_t)n;
    }
    fclose(f);
    if (!ok) { unlink(part); send_err(fd, 400, "Bad Request", "upload interrupted"); return; }
    ZipStats zs;
    if (zip_validate(part, &zs) != 0) {
        unlink(part);
        send_err(fd, 400, "Bad Request", zs.error[0] ? zs.error : "not a valid zip archive");
        return;
    }
    if (rename(part, final_path) != 0) {
        unlink(part);
        send_err(fd, 500, "Internal Server Error", "could not save upload");
        return;
    }
    const char* name = strrchr(final_path, '/');
    name = name ? name + 1 : final_path;
    char body[512];
    snprintf(body, sizeof body, "{\"ok\":true,\"name\":\"%s\"}", name);
    send_text(fd, 200, "OK", "application/json", body);
    (void)hdr;
}

static bool receive_body_to_file(int fd, const uint8_t* pre, size_t prelen,
                                 size_t content_len, const char* dest)
{
    FILE* f = fopen(dest, "wb");
    if (!f) return false;
    bool ok = true;
    if (prelen > content_len) prelen = content_len;
    if (prelen > 0 && fwrite(pre, 1, prelen, f) != prelen) ok = false;
    size_t written = prelen;
    char buf[16 * 1024];
    while (ok && written < content_len) {
        size_t want = content_len - written;
        if (want > sizeof buf) want = sizeof buf;
        ssize_t n = recv(fd, buf, want, 0);
        if (n <= 0) { ok = false; break; }
        if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) { ok = false; break; }
        written += (size_t)n;
    }
    fclose(f);
    return ok && written == content_len;
}

static void handle_delete(int fd, const char* target)
{
    char path[640] = "";
    if (!query_param(target, "path", path, sizeof path) || !path_is_backup(path)) {
        send_err(fd, 400, "Bad Request", "invalid backup path");
        return;
    }
    if (sh_rm_rf(path) != 0 && sh_dir_exists(path)) {
        send_err(fd, 500, "Internal Server Error", "could not delete backup");
        return;
    }
    sh_log("webui deleted backup %s", path);
    send_text(fd, 200, "OK", "application/json", "{\"ok\":true}");
}

static void handle_replace(int fd, const char* target, const uint8_t* pre,
                           size_t prelen, size_t content_len)
{
    if (content_len == 0) { send_err(fd, 400, "Bad Request", "empty upload"); return; }
    if (content_len > WEBUI_MAX_UPLOAD) { send_err(fd, 413, "Payload Too Large", "file too large"); return; }
    char path[640] = "";
    if (!query_param(target, "path", path, sizeof path) || !path_is_backup(path)) {
        send_err(fd, 400, "Bad Request", "invalid backup path");
        return;
    }
    sh_mkdir_p(SH_CACHE);
    char tmpzip[512], tmpdir[512], olddir[512];
    snprintf(tmpzip, sizeof tmpzip, SH_CACHE "/web-replace.zip");
    snprintf(tmpdir, sizeof tmpdir, SH_CACHE "/web-replace-new");
    snprintf(olddir, sizeof olddir, SH_CACHE "/web-replace-old");
    unlink(tmpzip);
    sh_rm_rf(tmpdir);
    sh_rm_rf(olddir);
    if (!receive_body_to_file(fd, pre, prelen, content_len, tmpzip)) {
        unlink(tmpzip);
        send_err(fd, 400, "Bad Request", "upload interrupted");
        return;
    }
    ZipStats zs;
    if (zip_validate(tmpzip, &zs) != 0) {
        unlink(tmpzip);
        send_err(fd, 400, "Bad Request", zs.error[0] ? zs.error : "not a valid zip archive");
        return;
    }
    if (zip_extract_safe(tmpzip, tmpdir, &zs) != 0) {
        unlink(tmpzip);
        sh_rm_rf(tmpdir);
        send_err(fd, 500, "Internal Server Error", zs.error[0] ? zs.error : "could not extract archive");
        return;
    }
    unlink(tmpzip);
    bool moved_old = false;
    if (sh_dir_exists(path)) {
        if (rename(path, olddir) != 0) {
            sh_rm_rf(tmpdir);
            send_err(fd, 500, "Internal Server Error", "could not move old backup aside");
            return;
        }
        moved_old = true;
    }
    if (rename(tmpdir, path) != 0) {
        if (moved_old) rename(olddir, path);
        sh_rm_rf(tmpdir);
        send_err(fd, 500, "Internal Server Error", "could not install replacement backup");
        return;
    }
    if (moved_old) sh_rm_rf(olddir);
    sh_log("webui replaced backup %s", path);
    send_text(fd, 200, "OK", "application/json", "{\"ok\":true}");
}

static void handle_logo(int fd)
{
    FILE* f = fopen("romfs:/icon.jpg", "rb");
    if (!f) { send_err(fd, 404, "Not Found", "logo missing"); return; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 512 * 1024) { fclose(f); send_err(fd, 500, "Internal Server Error", "bad logo"); return; }
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(f); send_err(fd, 500, "Internal Server Error", "out of memory"); return; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    send_header(fd, 200, "OK", "image/jpeg", n, NULL);
    send_all(fd, buf, n);
    free(buf);
}

static void handle_root(int fd)
{
    FILE* f = fopen("romfs:/web.html", "rb");
    if (!f) { send_text(fd, 200, "OK", "text/html", "<h1>SaveHub</h1><p>Web page missing.</p>"); return; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 128 * 1024) { fclose(f); send_err(fd, 500, "Internal Server Error", "bad page"); return; }
    char* buf = (char*)malloc((size_t)sz);
    if (!buf) { fclose(f); send_err(fd, 500, "Internal Server Error", "out of memory"); return; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    send_header(fd, 200, "OK", "text/html; charset=utf-8", n, NULL);
    send_all(fd, buf, n);
    free(buf);
}

static bool is_hex_tid(const char* tid)
{
    if (!tid || strlen(tid) != 16) return false;
    for (int i = 0; i < 16; i++) if (!isxdigit((unsigned char)tid[i])) return false;
    return true;
}

static void serve_icon_buf(int fd, const uint8_t* data, size_t len)
{
    const char* ctype = "image/jpeg";
    if (len >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') ctype = "image/png";
    send_header(fd, 200, "OK", ctype, len, NULL);
    send_all(fd, data, len);
}

static void handle_icon(int fd, const char* target)
{
    char tidraw[32] = "", tid[20] = "";
    if (!query_param(target, "tid", tidraw, sizeof tidraw) || !is_hex_tid(tidraw)) {
        send_err(fd, 400, "Bad Request", "invalid title id");
        return;
    }
    for (int i = 0; i < 16; i++) tid[i] = (char)tolower((unsigned char)tidraw[i]);
    tid[16] = 0;
    u64 id = strtoull(tid, NULL, 16);
    NsApplicationControlData* acd = (NsApplicationControlData*)malloc(sizeof(NsApplicationControlData));
    if (acd) {
        u64 actual = 0;
        if (savefs_control_data(id, acd, &actual)) {
            u64 icon_len = actual > sizeof(NacpStruct) ? actual - sizeof(NacpStruct) : 0;
            if (icon_len > 0 && icon_len <= sizeof acd->icon) {
                serve_icon_buf(fd, acd->icon, (size_t)icon_len);
                free(acd);
                return;
            }
        }
        free(acd);
    }
    char path[512];
    const char* candidates[2] = { NULL, NULL };
    char p1[512], p2[512];
    snprintf(p1, sizeof p1, "sdmc:/nx2-flow/cache/%s.jpg", tid);
    snprintf(p2, sizeof p2, SH_CACHE "/icons/%s.jpg", tid);
    candidates[0] = p1; candidates[1] = p2;
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s", candidates[i]);
        FILE* f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz <= 0 || sz > 2 * 1024 * 1024) { fclose(f); continue; }
        uint8_t* buf = (uint8_t*)malloc((size_t)sz);
        if (!buf) { fclose(f); continue; }
        size_t n = fread(buf, 1, (size_t)sz, f);
        fclose(f);
        if (n == (size_t)sz) serve_icon_buf(fd, buf, n);
        else send_err(fd, 500, "Internal Server Error", "icon read failed");
        free(buf);
        return;
    }
    send_err(fd, 404, "Not Found", "icon not found");
}

static void handle_client(int fd)
{
    char hdr[8192];
    size_t hlen = 0, hend = 0;
    bool found = false;
    while (!found && hlen < sizeof hdr - 1) {
        ssize_t n = recv(fd, hdr + hlen, sizeof hdr - 1 - hlen, 0);
        if (n <= 0) break;
        hlen += (size_t)n;
        hdr[hlen] = 0;
        char* end = strstr(hdr, "\r\n\r\n");
        if (end) { hend = (size_t)(end - hdr) + 4; found = true; }
    }
    if (!found) return;
    char method[16] = "", target[1024] = "";
    if (sscanf(hdr, "%15s %1023s", method, target) != 2) {
        send_err(fd, 400, "Bad Request", "bad request");
        return;
    }
    if (!strcmp(method, "GET") && (!strcmp(target, "/") || !strncmp(target, "/?", 2))) {
        handle_root(fd);
    } else if (!strcmp(method, "GET") && !strcmp(target, "/api/backups")) {
        handle_backups(fd);
    } else if (!strcmp(method, "GET") && !strcmp(target, "/logo.jpg")) {
        handle_logo(fd);
    } else if (!strcmp(method, "GET") && !strncmp(target, "/icon?", 6)) {
        handle_icon(fd, target);
    } else if (!strcmp(method, "GET") && !strncmp(target, "/download?", 10)) {
        handle_download(fd, target);
    } else if (!strcmp(method, "POST") && !strncmp(target, "/upload", 7)) {
        size_t clen = 0;
        if (!parse_content_length(hdr, &clen)) { send_err(fd, 411, "Length Required", "missing content length"); return; }
        const uint8_t* pre = (const uint8_t*)(hdr + hend);
        size_t prelen = hlen > hend ? hlen - hend : 0;
        handle_upload(fd, target, hdr, pre, prelen, clen);
    } else if (!strcmp(method, "POST") && !strncmp(target, "/replace?", 9)) {
        size_t clen = 0;
        if (!parse_content_length(hdr, &clen)) { send_err(fd, 411, "Length Required", "missing content length"); return; }
        const uint8_t* pre = (const uint8_t*)(hdr + hend);
        size_t prelen = hlen > hend ? hlen - hend : 0;
        handle_replace(fd, target, pre, prelen, clen);
    } else if (!strcmp(method, "POST") && !strncmp(target, "/delete?", 8)) {
        handle_delete(fd, target);
    } else {
        send_err(fd, 404, "Not Found", "not found");
    }
}

int webui_init(void)
{
    if (g_listen >= 0) return 0;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(WEBUI_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr*)&addr, sizeof addr) != 0 || listen(s, 4) != 0) {
        close(s);
        return -1;
    }
    g_listen = s;
    sh_log("webui listening on port %d", WEBUI_PORT);
    return 0;
}

void webui_poll(void)
{
    if (g_listen < 0) return;
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(g_listen, &rfds);
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    int r = select(g_listen + 1, &rfds, NULL, NULL, &tv);
    if (r <= 0) return;
    struct sockaddr_in cli;
    socklen_t cl = sizeof cli;
    int c = accept(g_listen, (struct sockaddr*)&cli, &cl);
    if (c < 0) return;
    struct timeval to;
    to.tv_sec = 30;
    to.tv_usec = 0;
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof to);
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof to);
    handle_client(c);
    close(c);
}

void webui_shutdown(void)
{
    if (g_listen >= 0) { close(g_listen); g_listen = -1; }
}

bool webui_get_url(char* out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = 0;
    u32 ip = 0;
    if (R_FAILED(nifmGetCurrentIpAddress(&ip)) || ip == 0) return false;
    snprintf(out, cap, "http://%u.%u.%u.%u:%d",
             (unsigned)(ip & 0xFF), (unsigned)((ip >> 8) & 0xFF),
             (unsigned)((ip >> 16) & 0xFF), (unsigned)((ip >> 24) & 0xFF), WEBUI_PORT);
    return true;
}
