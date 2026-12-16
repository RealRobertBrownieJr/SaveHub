#include "api.h"
#include "common.h"
#include "http.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char* err, size_t cap, const char* msg)
{
    if (err && cap) sh_strcpy(err, cap, msg);
}

static void url_encode(const char* in, char* out, size_t cap)
{
    size_t o = 0;
    if (!cap) return;
    for (const unsigned char* p = (const unsigned char*)in; *p && o + 4 < cap; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
            *p == '-' || *p == '_' || *p == '.' || *p == '~') out[o++] = (char)*p;
        else o += (size_t)snprintf(out + o, cap - o, "%%%02X", *p);
    }
    out[o] = 0;
}

/* Find "key": [ ... ] and call cb for each top-level {...} object. */
int json_array_objects(const char* json, const char* array_key, JsonObjFn cb, void* ud)
{
    if (!json || !array_key) return 0;
    char pat[96];
    snprintf(pat, sizeof pat, "\"%s\"", array_key);
    const char* p = json;
    int count = 0;
    while ((p = strstr(p, pat)) != NULL) {
        const char* q = p + strlen(pat);
        while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
        if (*q != ':') { p = q; continue; }
        q++;
        while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
        if (*q != '[') { p = q; continue; }
        q++;
        int depth = 0;
        const char* start = NULL;
        bool in_str = false, esc = false;
        for (; *q; q++) {
            char c = *q;
            if (in_str) {
                if (esc) esc = false;
                else if (c == '\\') esc = true;
                else if (c == '"') in_str = false;
                continue;
            }
            if (c == '"') { in_str = true; continue; }
            if (c == '{') {
                if (depth == 0) start = q;
                depth++;
            } else if (c == '}') {
                if (depth > 0) {
                    depth--;
                    if (depth == 0 && start && cb) {
                        cb(start, (size_t)(q - start + 1), ud);
                        count++;
                    }
                }
            } else if (c == ']' && depth == 0) {
                break;
            }
        }
        return count; /* only first matching array */
    }
    return count;
}

typedef struct {
    char* err;
    size_t err_cap;
} ErrCtx;

static int get_err(const char* resp, char* err, size_t cap)
{
    if (resp && sh_json_get_str(resp, "message", err, cap)) return 1;
    if (err && cap) sh_strcpy(err, cap, "request failed");
    return 0;
}

static void parse_save(const char* obj, size_t len, void* ud)
{
    ApiSave* s = (ApiSave*)ud;
    (void)len;
    memset(s, 0, sizeof *s);
    double d;
    s->id = (int)(d = 0);
    sh_json_get_num(obj, "id", &d); s->id = (int)d;
    sh_json_get_str(obj, "game_title_id", s->game_title_id, sizeof s->game_title_id);
    sh_json_get_str(obj, "game_name", s->game_name, sizeof s->game_name);
    sh_json_get_str(obj, "title", s->title, sizeof s->title);
    sh_json_get_str(obj, "uploader", s->uploader, sizeof s->uploader); /* nested username fallback below */
    if (!s->uploader[0]) sh_json_get_str(obj, "username", s->uploader, sizeof s->uploader);
    sh_json_get_str(obj, "description", s->description, sizeof s->description);
    sh_json_get_str(obj, "tags", s->tags, sizeof s->tags); /* array -> not a string; handled below */
    sh_json_get_str(obj, "game_version", s->game_version, sizeof s->game_version);
    sh_json_get_str(obj, "required_dlc", s->dlc, sizeof s->dlc);
    sh_json_get_str(obj, "compatibility", s->compat, sizeof s->compat);
    sh_json_get_str(obj, "sha256", s->sha256, sizeof s->sha256);
    sh_json_get_num(obj, "file_size", &d); s->file_size = (long long)d;
    sh_json_get_num(obj, "unpacked_size", &d); s->unpacked_size = (long long)d;
    sh_json_get_num(obj, "file_count", &d); s->file_count = (int)d;
    sh_json_get_num(obj, "download_count", &d); s->downloads = (int)d;
    sh_json_get_num(obj, "average", &d); s->rating = d;
    sh_json_get_num(obj, "count", &d); s->rating_count = (int)d;
    sh_json_get_num(obj, "created_at", &d); s->created_at = (long long)d;
}

/* tags come as ["a","b"]; extract joined string manually */
static void parse_tags(const char* obj, char* out, size_t cap)
{
    out[0] = 0;
    const char* p = strstr(obj, "\"tags\"");
    if (!p) return;
    p = strchr(p, '[');
    if (!p) return;
    p++;
    size_t o = 0;
    while (*p && *p != ']') {
        if (*p == '"') {
            p++;
            char tmp[64];
            size_t t = 0;
            while (*p && *p != '"' && t + 1 < sizeof tmp) {
                if (*p == '\\' && p[1]) p++;
                tmp[t++] = *p++;
            }
            tmp[t] = 0;
            if (*p == '"') p++;
            if (t) {
                if (o && o + 3 < cap) { out[o++] = ','; out[o++] = ' '; }
                for (size_t i = 0; i < t && o + 1 < cap; i++) out[o++] = tmp[i];
            }
        } else p++;
    }
    out[o] = 0;
}

static void parse_game(const char* obj, size_t len, void* ud)
{
    ApiGame* g = (ApiGame*)ud;
    (void)len;
    memset(g, 0, sizeof *g);
    sh_json_get_str(obj, "title_id", g->title_id, sizeof g->title_id);
    sh_json_get_str(obj, "name", g->name, sizeof g->name);
    double d = 0;
    sh_json_get_num(obj, "save_count", &d); g->save_count = (int)d;
    sh_json_get_num(obj, "download_count", &d); g->downloads = (int)d;
    g->has_icon = strstr(obj, "icon_url\":\"") != NULL && strstr(obj, "icon_url\":null") == NULL;
}

static void collect_save(const char* obj, size_t len, void* ud)
{
    struct { ApiSave* arr; int* n; int max; }* c = ud;
    if (*c->n >= c->max) return;
    ApiSave* s = &c->arr[*c->n];
    parse_save(obj, len, s);
    parse_tags(obj, s->tags, sizeof s->tags);
    (*c->n)++;
}

static void collect_game(const char* obj, size_t len, void* ud)
{
    struct { ApiGame* arr; int* n; int max; }* c = ud;
    if (*c->n >= c->max) return;
    parse_game(obj, len, &c->arr[*c->n]);
    (*c->n)++;
}

int api_fetch_games(const char* query, ApiGame* out, int max)
{
    char qe[256] = "";
    char path[512];
    if (query && query[0]) {
        url_encode(query, qe, sizeof qe);
        snprintf(path, sizeof path, "/api/v1/games?q=%s&limit=%d", qe, max);
    } else {
        snprintf(path, sizeof path, "/api/v1/games?limit=%d", max);
    }
    char* resp = NULL;
    int status = 0;
    if (http_get(path, false, &resp, &status) != 0 || status != 200 || !resp) { free(resp); return -1; }
    int n = 0;
    struct { ApiGame* arr; int* n; int max; } c = {out, &n, max};
    json_array_objects(resp, "games", collect_game, &c);
    free(resp);
    return n;
}

int api_fetch_stats(int* saves_out)
{
    char* resp = NULL;
    int status = 0;
    if (http_get("/api/v1/stats", false, &resp, &status) != 0 || status != 200 || !resp) { free(resp); return -1; }
    double d = 0;
    int n = sh_json_get_num(resp, "saves", &d) ? (int)d : -1;
    free(resp);
    if (saves_out) *saves_out = n;
    return n;
}

int api_fetch_saves(const char* title_id, const char* sort, const char* query, ApiSave* out, int max)
{
    char qe[256] = "";
    char path[512];
    if (query && query[0]) {
        url_encode(query, qe, sizeof qe);
        snprintf(path, sizeof path, "/api/v1/games/%s/saves?sort=%s&q=%s&limit=%d", title_id, sort ? sort : "newest", qe, max);
    } else {
        snprintf(path, sizeof path, "/api/v1/games/%s/saves?sort=%s&limit=%d", title_id, sort ? sort : "newest", max);
    }
    char* resp = NULL;
    int status = 0;
    if (http_get(path, false, &resp, &status) != 0 || status != 200 || !resp) { free(resp); return -1; }
    int n = 0;
    struct { ApiSave* arr; int* n; int max; } c = {out, &n, max};
    json_array_objects(resp, "saves", collect_save, &c);
    free(resp);
    return n;
}

int api_fetch_feed(const char* type, ApiSave* out, int max)
{
    char path[256];
    snprintf(path, sizeof path, "/api/v1/feed?type=%s&limit=%d", type, max);
    char* resp = NULL;
    int status = 0;
    if (http_get(path, false, &resp, &status) != 0 || status != 200 || !resp) { free(resp); return -1; }
    int n = 0;
    struct { ApiSave* arr; int* n; int max; } c = {out, &n, max};
    json_array_objects(resp, "saves", collect_save, &c);
    free(resp);
    return n;
}

int api_fetch_my_recent(const char* username, ApiSave* out, int max)
{
    if (!username || !username[0]) return 0;
    char ue[128] = "";
    url_encode(username, ue, sizeof ue);
    char path[320];
    snprintf(path, sizeof path, "/api/v1/feed?type=recent&limit=%d&uploader=%s", max, ue);
    char* resp = NULL;
    int status = 0;
    if (http_get(path, false, &resp, &status) != 0 || status != 200 || !resp) { free(resp); return -1; }
    int n = 0;
    struct { ApiSave* arr; int* n; int max; } c = {out, &n, max};
    json_array_objects(resp, "saves", collect_save, &c);
    free(resp);
    return n;
}

int api_fetch_save(int id, ApiSave* out)
{
    char path[128];
    snprintf(path, sizeof path, "/api/v1/saves/%d", id);
    char* resp = NULL;
    int status = 0;
    if (http_get(path, false, &resp, &status) != 0 || status != 200 || !resp) { free(resp); return -1; }
    parse_save(resp, strlen(resp), out);
    parse_tags(resp, out->tags, sizeof out->tags);
    free(resp);
    return 0;
}

int api_fetch_game(const char* title_id, ApiGame* out)
{
    char path[128];
    snprintf(path, sizeof path, "/api/v1/games/%s", title_id);
    char* resp = NULL;
    int status = 0;
    if (http_get(path, false, &resp, &status) != 0 || status != 200 || !resp) { free(resp); return -1; }
    parse_game(resp, strlen(resp), out);
    free(resp);
    return 0;
}

static int auth_call(const char* path, const char* username, const char* password, ApiAuthResult* out)
{
    char eu[256], ep[256], body[1024];
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    sh_json_escape(username, eu, sizeof eu);
    sh_json_escape(password, ep, sizeof ep);
    snprintf(body, sizeof body, "{\"username\":\"%s\",\"password\":\"%s\",\"display_name\":\"%s\"}", eu, ep, eu);
    char* resp = NULL;
    int status = 0;
    int rc = http_post_json(path, false, body, &resp, &status);
    if (rc != 0) { set_err(out->error, sizeof out->error, "network error: cannot reach server"); free(resp); return -1; }
    if (status != 200 && status != 201) {
        if (!get_err(resp, out->error, sizeof out->error)) set_err(out->error, sizeof out->error, "authentication failed");
        free(resp);
        return -1;
    }
    sh_json_get_str(resp, "token", out->token, sizeof out->token);
    sh_json_get_str(resp, "username", out->username, sizeof out->username);
    sh_json_get_str(resp, "display_name", out->display_name, sizeof out->display_name);
    free(resp);
    return out->token[0] ? 0 : -1;
}

int api_login(const char* username, const char* password, ApiAuthResult* out)
{
    return auth_call("/api/v1/auth/login", username, password, out);
}

int api_register(const char* username, const char* password, ApiAuthResult* out)
{
    return auth_call("/api/v1/auth/register", username, password, out);
}

int api_device_auth(const char* device_key, const char* display_name, ApiAuthResult* out)
{
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    char ek[200], ed[200], body[600];
    sh_json_escape(device_key, ek, sizeof ek);
    sh_json_escape(display_name ? display_name : "", ed, sizeof ed);
    snprintf(body, sizeof body, "{\"device_key\":\"%s\",\"display_name\":\"%s\"}", ek, ed);
    char* resp = NULL;
    int status = 0;
    int rc = http_post_json("/api/v1/auth/device", false, body, &resp, &status);
    sh_log("device_auth rc=%d status=%d resp=%.160s", rc, status, resp ? resp : "(null)");
    if (rc != 0) { set_err(out->error, sizeof out->error, "network error: cannot reach server"); free(resp); return -1; }
    if (status != 200 && status != 201) {
        if (!get_err(resp, out->error, sizeof out->error)) set_err(out->error, sizeof out->error, "device sign-in failed");
        free(resp);
        return -1;
    }
    sh_json_get_str(resp, "token", out->token, sizeof out->token);
    sh_json_get_str(resp, "username", out->username, sizeof out->username);
    sh_json_get_str(resp, "display_name", out->display_name, sizeof out->display_name);
    free(resp);
    return out->token[0] ? 0 : -1;
}

int api_update_me(const char* username, const char* display_name, ApiAuthResult* out)
{
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    char eu[200], ed[200], body[600];
    sh_json_escape(username ? username : "", eu, sizeof eu);
    sh_json_escape(display_name ? display_name : "", ed, sizeof ed);
    if (display_name && display_name[0])
        snprintf(body, sizeof body, "{\"username\":\"%s\",\"display_name\":\"%s\"}", eu, ed);
    else
        snprintf(body, sizeof body, "{\"username\":\"%s\"}", eu);
    char* resp = NULL;
    int status = 0;
    int rc = http_request("PATCH", "/api/v1/users/me", true, "application/json",
                          (const uint8_t*)body, strlen(body), NULL, NULL, &status, &resp, NULL, 0);
    if (rc != 0) { set_err(out->error, sizeof out->error, "network error: cannot reach server"); free(resp); return -1; }
    if (status != 200) {
        if (!get_err(resp, out->error, sizeof out->error)) set_err(out->error, sizeof out->error, "could not update profile");
        free(resp);
        return -1;
    }
    sh_json_get_str(resp, "username", out->username, sizeof out->username);
    sh_json_get_str(resp, "display_name", out->display_name, sizeof out->display_name);
    free(resp);
    return 0;
}

int api_get_me(ApiAuthResult* out)
{
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    char* resp = NULL;
    int status = 0;
    int rc = http_get("/api/v1/users/me", true, &resp, &status);
    if (rc != 0) {
        set_err(out->error, sizeof out->error, "network error: cannot reach server");
        free(resp);
        return -1;
    }
    if (status != 200) {
        if (!get_err(resp, out->error, sizeof out->error))
            set_err(out->error, sizeof out->error, status == 401 ? "account token is invalid or expired" : "could not read account");
        free(resp);
        return -1;
    }
    sh_json_get_str(resp, "username", out->username, sizeof out->username);
    sh_json_get_str(resp, "display_name", out->display_name, sizeof out->display_name);
    free(resp);
    return out->username[0] ? 0 : -1;
}

int api_upload_save(const char* zip_path, const char* meta_json, const char* sha_hex,
                    int* out_save_id, char* err, size_t err_cap)
{
    char* resp = NULL;
    int status = 0;
    int rc = http_post_json("/api/v1/uploads", true, meta_json, &resp, &status);
    if (rc != 0) { set_err(err, err_cap, "network error (upload start)"); free(resp); return -1; }
    if (status != 201) { get_err(resp, err, err_cap); free(resp); return -1; }
    char upload_id[32] = "";
    sh_json_get_str(resp, "upload_id", upload_id, sizeof upload_id);
    free(resp); resp = NULL;
    if (!upload_id[0]) { set_err(err, err_cap, "server did not return upload id"); return -1; }

    char path[128];
    snprintf(path, sizeof path, "/api/v1/uploads/%s", upload_id);
    rc = http_request("PUT", path, true, "application/zip", NULL, 0, zip_path, sha_hex, &status, &resp, NULL, 0);
    if (rc != 0) { set_err(err, err_cap, "network error (archive upload)"); free(resp); return -1; }
    if (status != 200) { get_err(resp, err, err_cap); free(resp); return -1; }
    free(resp); resp = NULL;

    snprintf(path, sizeof path, "/api/v1/uploads/%s/commit", upload_id);
    rc = http_post_json(path, true, "{}", &resp, &status);
    if (rc != 0) { set_err(err, err_cap, "network error (commit)"); free(resp); return -1; }
    if (status == 409) {
        if (!get_err(resp, err, err_cap)) set_err(err, err_cap, "duplicate archive already exists");
        free(resp);
        return -2;
    }
    if (status != 201) { get_err(resp, err, err_cap); free(resp); return -1; }
    double d = 0;
    sh_json_get_num(resp, "id", &d);
    if (out_save_id) *out_save_id = (int)d;
    free(resp);
    return 0;
}

int api_rate(int save_id, int rating, char* err, size_t err_cap)
{
    char path[128], body[64];
    snprintf(path, sizeof path, "/api/v1/saves/%d/rate", save_id);
    snprintf(body, sizeof body, "{\"rating\":%d}", rating);
    char* resp = NULL;
    int status = 0;
    int rc = http_post_json(path, true, body, &resp, &status);
    if (rc != 0) { set_err(err, err_cap, "network error"); free(resp); return -1; }
    if (status != 200) { get_err(resp, err, err_cap); free(resp); return -1; }
    free(resp);
    return 0;
}

int api_report(int save_id, const char* reason, const char* details, char* err, size_t err_cap)
{
    char path[128], er[128], ed[512], body[800];
    snprintf(path, sizeof path, "/api/v1/saves/%d/report", save_id);
    sh_json_escape(reason, er, sizeof er);
    sh_json_escape(details, ed, sizeof ed);
    snprintf(body, sizeof body, "{\"reason\":\"%s\",\"details\":\"%s\"}", er, ed);
    char* resp = NULL;
    int status = 0;
    int rc = http_post_json(path, true, body, &resp, &status);
    if (rc != 0) { set_err(err, err_cap, "network error"); free(resp); return -1; }
    if (status != 201) { get_err(resp, err, err_cap); free(resp); return -1; }
    free(resp);
    return 0;
}

int api_delete_save(int save_id, char* err, size_t err_cap)
{
    char path[128];
    snprintf(path, sizeof path, "/api/v1/saves/%d", save_id);
    char* resp = NULL;
    int status = 0;
    int rc = http_request("DELETE", path, true, NULL, NULL, 0, NULL, NULL, &status, &resp, NULL, 0);
    if (rc != 0) { set_err(err, err_cap, "network error"); free(resp); return -1; }
    if (status != 200) { if (!get_err(resp, err, err_cap)) set_err(err, err_cap, "delete failed"); free(resp); return -1; }
    free(resp);
    return 0;
}

int api_put_icon(const char* title_id, const uint8_t* jpeg, size_t len)
{
    char path[128];
    snprintf(path, sizeof path, "/api/v1/games/%s/icon", title_id);
    char* resp = NULL;
    int status = 0;
    int rc = http_put_bytes(path, true, "image/jpeg", jpeg, len, NULL, &resp, &status);
    free(resp);
    return (rc == 0 && status == 200) ? 0 : -1;
}

int api_download_save(int save_id, const char* dest_path, void (*progress)(uint64_t, uint64_t))
{
    char path[128];
    snprintf(path, sizeof path, "/api/v1/saves/%d/download", save_id);
    int status = 0;
    int rc = http_download(path, dest_path, progress, &status);
    if (rc != 0) return -1;
    if (status != 200) return -2;
    return 0;
}
