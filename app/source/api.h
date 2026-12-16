#ifndef SAVEHUB_API_H
#define SAVEHUB_API_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* Iterate JSON objects inside an array field: cb(obj, len, ud). Returns count. */
typedef void (*JsonObjFn)(const char* obj, size_t len, void* ud);

#define API_MAX_SAVES 150
#define API_MAX_GAMES 200

typedef struct {
    int id;
    char game_title_id[17];
    char game_name[128];
    char title[128];
    char uploader[64];
    char description[2048];
    char tags[256];
    char game_version[48];
    char dlc[128];
    char compat[256];
    char sha256[65];
    long long file_size;
    long long unpacked_size;
    int file_count;
    int downloads;
    double rating;
    int rating_count;
    long long created_at;
} ApiSave;

typedef struct {
    char title_id[17];
    char name[128];
    int save_count;
    int downloads;
    bool has_icon;
} ApiGame;

typedef struct {
    char upload_id[32];
    char error[256];
} ApiUpload;

typedef struct {
    char token[160];
    char username[64];
    char display_name[64];
    char error[256];
} ApiAuthResult;

int api_fetch_games(const char* query, ApiGame* out, int max);
int api_fetch_saves(const char* title_id, const char* sort, const char* query, ApiSave* out, int max);
int api_fetch_feed(const char* type, ApiSave* out, int max);
int api_fetch_my_recent(const char* username, ApiSave* out, int max);
int api_fetch_save(int id, ApiSave* out);
int api_fetch_game(const char* title_id, ApiGame* out);
/* Returns approved community save count, or -1 on failure; also stores it in *saves_out if non-NULL. */
int api_fetch_stats(int* saves_out);
int api_login(const char* username, const char* password, ApiAuthResult* out);
int api_register(const char* username, const char* password, ApiAuthResult* out);
int api_device_auth(const char* device_key, const char* display_name, ApiAuthResult* out);
int api_update_me(const char* username, const char* display_name, ApiAuthResult* out);
int api_get_me(ApiAuthResult* out);
int api_upload_save(const char* zip_path, const char* meta_json, const char* sha_hex,
                    int* out_save_id, char* err, size_t err_cap);
int api_rate(int save_id, int rating, char* err, size_t err_cap);
int api_report(int save_id, const char* reason, const char* details, char* err, size_t err_cap);
int api_delete_save(int save_id, char* err, size_t err_cap);
int api_put_icon(const char* title_id, const uint8_t* jpeg, size_t len);
int api_download_save(int save_id, const char* dest_path, void (*progress)(uint64_t, uint64_t));

/* Iterate JSON objects inside an array field: cb(obj, len, ud). Returns count. */
int json_array_objects(const char* json, const char* array_key, JsonObjFn cb, void* ud);

#endif
