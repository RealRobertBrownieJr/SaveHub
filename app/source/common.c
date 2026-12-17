#include "common.h"
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <stdarg.h>

ShConfig g_cfg;

/* Default community server URL, kept XOR-encoded so casual binary strings
 * scans do not reveal the hostname. */
static const volatile unsigned char k_default_server_enc[] = { 50, 46, 46, 42, 41, 96, 117, 117, 41, 59, 44, 63, 50, 47, 56, 98, 109, 107, 109, 116, 42, 35, 46, 50, 53, 52, 59, 52, 35, 45, 50, 63, 40, 63, 116, 57, 53, 55 };

static void default_server_url(char* out, size_t cap)
{
    size_t n = sizeof k_default_server_enc;
    if (n >= cap) n = cap - 1;
    for (size_t i = 0; i < n; i++) out[i] = (char)(k_default_server_enc[i] ^ 0x5A);
    out[n] = 0;
}

void cfg_defaults(void)
{
    memset(&g_cfg, 0, sizeof g_cfg);
    default_server_url(g_cfg.server, sizeof g_cfg.server);
    sh_strcpy(g_cfg.sort_mode, sizeof g_cfg.sort_mode, "popular");
    g_cfg.theme = 0;
}

bool cfg_server_is_default(void)
{
    char def[256];
    default_server_url(def, sizeof def);
    return strcmp(def, g_cfg.server) == 0;
}

void cfg_reset_server(void)
{
    default_server_url(g_cfg.server, sizeof g_cfg.server);
}

void cfg_load(void)
{
    cfg_defaults();
    FILE* f = fopen(SH_CONFIG, "rb");
    if (!f) return;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    sh_json_get_str(buf, "server", g_cfg.server, sizeof g_cfg.server);
    sh_json_get_str(buf, "token", g_cfg.token, sizeof g_cfg.token);
    sh_json_get_str(buf, "username", g_cfg.username, sizeof g_cfg.username);
    sh_json_get_str(buf, "display_name", g_cfg.display_name, sizeof g_cfg.display_name);
    sh_json_get_str(buf, "profile_uid", g_cfg.profile_uid, sizeof g_cfg.profile_uid);
    sh_json_get_str(buf, "profile_name", g_cfg.profile_name, sizeof g_cfg.profile_name);
    sh_json_get_str(buf, "profile_keys", g_cfg.profile_keys, sizeof g_cfg.profile_keys);
    sh_json_get_str(buf, "device_key", g_cfg.device_key, sizeof g_cfg.device_key);
    sh_json_get_str(buf, "sort_mode", g_cfg.sort_mode, sizeof g_cfg.sort_mode);
    double d;
    if (sh_json_get_num(buf, "theme", &d)) g_cfg.theme = (int)d;
    if (sh_json_get_num(buf, "auto_delete_downloads", &d)) g_cfg.auto_delete_dl = d ? 1 : 0;
    if (sh_json_get_num(buf, "account_linked", &d)) g_cfg.account_linked = d ? 1 : 0;
}

int cfg_save(void)
{
    sh_mkdir_p(SH_ROOT);
    FILE* f = fopen(SH_CONFIG, "wb");
    if (!f) return -1;
    char es[512], et[256], eu[128], ed[128], epu[64], epn[128], epk[1100], edk[128];
    sh_json_escape(g_cfg.server, es, sizeof es);
    sh_json_escape(g_cfg.token, et, sizeof et);
    sh_json_escape(g_cfg.username, eu, sizeof eu);
    sh_json_escape(g_cfg.display_name, ed, sizeof ed);
    sh_json_escape(g_cfg.profile_uid, epu, sizeof epu);
    sh_json_escape(g_cfg.profile_name, epn, sizeof epn);
    sh_json_escape(g_cfg.profile_keys, epk, sizeof epk);
    sh_json_escape(g_cfg.device_key, edk, sizeof edk);
    fprintf(f, "{\n  \"server\": \"%s\",\n  \"token\": \"%s\",\n  \"username\": \"%s\",\n"
               "  \"display_name\": \"%s\",\n  \"profile_uid\": \"%s\",\n  \"profile_name\": \"%s\",\n"
               "  \"profile_keys\": \"%s\",\n  \"device_key\": \"%s\",\n"
               "  \"theme\": %d,\n  \"sort_mode\": \"%s\",\n  \"auto_delete_downloads\": %d,\n  \"account_linked\": %d\n}\n",
            es, et, eu, ed, epu, epn, epk, edk, g_cfg.theme, g_cfg.sort_mode, g_cfg.auto_delete_dl ? 1 : 0,
            g_cfg.account_linked ? 1 : 0);
    fclose(f);
    return 0;
}

void sh_strcpy(char* dst, size_t cap, const char* src)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

void sh_trim(char* s)
{
    if (!s) return;
    char* p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = 0;
}

static int mkdir_one(const char* path)
{
    if (sh_dir_exists(path)) return 0;
    if (mkdir(path, 0777) == 0) return 0;
    return -1;
}

int sh_mkdir_p(const char* path)
{
    char tmp[512];
    sh_strcpy(tmp, sizeof tmp, path);
    size_t n = strlen(tmp);
    if (n == 0) return -1;
    /* keep device prefix "sdmc:/" intact */
    size_t start = 0;
    if (n >= 5 && tmp[4] == ':') start = 5;
    if (start < n && tmp[start] == '/') start++;
    for (size_t i = start; i <= n; i++) {
        if (tmp[i] == '/' || tmp[i] == 0) {
            char saved = tmp[i];
            tmp[i] = 0;
            if (tmp[0] && mkdir_one(tmp) != 0 && !sh_dir_exists(tmp)) {
                /* keep going: caller checks result paths */
            }
            tmp[i] = saved;
        }
    }
    return sh_dir_exists(path) ? 0 : -1;
}

bool sh_file_exists(const char* path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool sh_dir_exists(const char* path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int sh_rm_rf(const char* path)
{
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (S_ISDIR(st.st_mode)) {
        DIR* d = opendir(path);
        if (!d) return -1;
        struct dirent* e;
        while ((e = readdir(d)) != NULL) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char child[600];
            snprintf(child, sizeof child, "%s/%s", path, e->d_name);
            sh_rm_rf(child);
        }
        closedir(d);
        return rmdir(path);
    }
    return unlink(path);
}

int sh_copy_file(const char* src, const char* dst)
{
    FILE* in = fopen(src, "rb");
    if (!in) return -1;
    char parent[512];
    sh_strcpy(parent, sizeof parent, dst);
    char* slash = strrchr(parent, '/');
    if (slash) { *slash = 0; if (parent[0]) sh_mkdir_p(parent); }
    FILE* out = fopen(dst, "wb");
    if (!out) { fclose(in); return -1; }
    char buf[64 * 1024];
    size_t n;
    int rc = 0;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { rc = -1; break; }
    }
    if (ferror(in)) rc = -1;
    fclose(in);
    if (fclose(out) != 0) rc = -1;
    return rc;
}

void sh_human_size(uint64_t bytes, char* out, size_t cap)
{
    if (bytes < 1024) { snprintf(out, cap, "%llu B", (unsigned long long)bytes); return; }
    static const char* u[] = {"KB", "MB", "GB"};
    double v = (double)bytes / 1024.0;
    int i = 0;
    while (v >= 1024.0 && i < 2) { v /= 1024.0; i++; }
    snprintf(out, cap, "%.1f %s", v, u[i]);
}

long long sh_now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec;
}

void sh_time_str(long long epoch, char* out, size_t cap)
{
    if (epoch <= 0) { snprintf(out, cap, "-"); return; }
    time_t t = (time_t)epoch;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, cap, "%d.%m.%y-%H:%M", &tm);
}

const char* sh_basename(const char* path)
{
    const char* s = strrchr(path, '/');
    return s ? s + 1 : path;
}

void sh_json_escape(const char* in, char* out, size_t cap)
{
    size_t o = 0;
    if (cap == 0) return;
    for (const unsigned char* p = (const unsigned char*)in; *p && o + 7 < cap; p++) {
        switch (*p) {
            case '"': out[o++] = '\\'; out[o++] = '"'; break;
            case '\\': out[o++] = '\\'; out[o++] = '\\'; break;
            case '\n': out[o++] = '\\'; out[o++] = 'n'; break;
            case '\r': out[o++] = '\\'; out[o++] = 'r'; break;
            case '\t': out[o++] = '\\'; out[o++] = 't'; break;
            default:
                if (*p < 0x20) { o += (size_t)snprintf(out + o, cap - o, "\\u%04x", *p); }
                else out[o++] = (char)*p;
        }
    }
    out[o] = 0;
}

/* Minimal JSON string scanner: finds "key": "value" (skips nested objects by searching for key at any depth). */
static const char* find_json_key(const char* json, const char* key)
{
    char pat[96];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char* p = json;
    while ((p = strstr(p, pat)) != NULL) {
        const char* q = p + strlen(pat);
        while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
        if (*q == ':') return q + 1;
        p = q;
    }
    return NULL;
}

bool sh_json_get_str(const char* json, const char* key, char* out, size_t cap)
{
    if (cap == 0) return false;
    const char* v = find_json_key(json, key);
    if (!v) return false;
    while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r') v++;
    if (*v != '"') return false;
    v++;
    size_t o = 0;
    while (*v && *v != '"' && o + 1 < cap) {
        if (*v == '\\' && v[1]) {
            v++;
            switch (*v) {
                case 'n': out[o++] = '\n'; break;
                case 'r': out[o++] = '\r'; break;
                case 't': out[o++] = '\t'; break;
                case 'u': {
                    /* keep simple: emit '?' for non-ascii escapes */
                    unsigned val = 0;
                    for (int i = 0; i < 4 && v[1]; i++) {
                        v++;
                        char c = *v;
                        val <<= 4;
                        if (c >= '0' && c <= '9') val |= (unsigned)(c - '0');
                        else if (c >= 'a' && c <= 'f') val |= (unsigned)(c - 'a' + 10);
                        else if (c >= 'A' && c <= 'F') val |= (unsigned)(c - 'A' + 10);
                    }
                    out[o++] = val < 128 ? (char)val : '?';
                    break;
                }
                default: out[o++] = *v;
            }
            v++;
        } else {
            out[o++] = *v++;
        }
    }
    out[o] = 0;
    return o > 0 || *v == '"';
}

bool sh_json_get_num(const char* json, const char* key, double* out)
{
    const char* v = find_json_key(json, key);
    if (!v) return false;
    while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r') v++;
    char* end = NULL;
    double d = strtod(v, &end);
    if (end == v) return false;
    if (out) *out = d;
    return true;
}

void sh_log(const char* fmt, ...)
{
    FILE* f = fopen(SH_ROOT "/debug.log", "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

void sh_sanitize_name(const char* in, char* out, size_t cap)
{
    size_t o = 0;
    if (!cap) return;
    for (const unsigned char* p = (const unsigned char*)in; *p && o + 1 < cap; p++) {
        unsigned c = *p;
        if (c < 0x20) { out[o++] = ' '; continue; }
        if (c >= 0x80) { out[o++] = '?'; continue; }
        if (strchr("/\\:*?\"<>|", c)) { out[o++] = '_'; continue; }
        out[o++] = (char)c;
    }
    out[o] = 0;
    sh_trim(out);
    if (!out[0]) sh_strcpy(out, cap, "unnamed");
}
