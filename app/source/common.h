#ifndef SAVEHUB_COMMON_H
#define SAVEHUB_COMMON_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define SH_ROOT      "sdmc:/switch/SaveHub"
#define SH_BACKUPS   "sdmc:/switch/SaveHub/backups"
#define SH_DOWNLOADS "sdmc:/switch/SaveHub/downloads"
#define SH_STAGING   "sdmc:/switch/SaveHub/staging"
#define SH_CACHE     "sdmc:/switch/SaveHub/cache"
#define SH_CONFIG    "sdmc:/switch/SaveHub/config.json"
#define SH_ACCOUNT_FILE "sdmc:/switch/SaveHub/account.token"
#define SH_CP_BACKUPS "sdmc:/switch/Checkpoint/saves"

#define SH_VERSION "0.1.5"

typedef struct {
    char server[256];
    char token[160];
    char username[64];
    char display_name[64];
    char profile_uid[40];    /* Switch profile this account belongs to */
    char profile_name[64];   /* Switch profile nickname */
    char profile_keys[1024]; /* "uidhex=devicekey|..." one key per Switch profile */
    char device_key[80];
    int theme;       /* 0 dark, 1 light */
    char sort_mode[16];
    int auto_delete_dl; /* delete archive from Downloads after restoring from it */
    int account_linked; /* 1 = account token file / shared account across consoles */
} ShConfig;

extern ShConfig g_cfg;

void cfg_defaults(void);
void cfg_load(void);
int  cfg_save(void);
bool cfg_server_is_default(void);
void cfg_reset_server(void);

void sh_strcpy(char* dst, size_t cap, const char* src);
void sh_trim(char* s);
int  sh_mkdir_p(const char* path);
int  sh_rm_rf(const char* path);
bool sh_file_exists(const char* path);
bool sh_dir_exists(const char* path);
int  sh_copy_file(const char* src, const char* dst);
void sh_human_size(uint64_t bytes, char* out, size_t cap);
void sh_time_str(long long epoch, char* out, size_t cap);
long long sh_now(void);
const char* sh_basename(const char* path);
void sh_json_escape(const char* in, char* out, size_t cap);
/* Extract a JSON string field into out; returns true if found. */
bool sh_json_get_str(const char* json, const char* key, char* out, size_t cap);
bool sh_json_get_num(const char* json, const char* key, double* out);
void sh_sanitize_name(const char* in, char* out, size_t cap);
void sh_log(const char* fmt, ...);

#endif
