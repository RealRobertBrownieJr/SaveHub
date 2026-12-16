#ifndef SAVEHUB_SAVEFS_H
#define SAVEHUB_SAVEFS_H

#include <switch.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char id[17];
    char name[128];
    char version[32];
    bool has_save;
    uint64_t save_size;
} TitleEntry;

typedef struct {
    uint64_t app_id;
    AccountUid uid;
    uint64_t save_id;
    uint64_t system_save_id;
    uint8_t type;
    uint8_t rank;
    uint8_t space;
    uint64_t size;
    bool valid;
} SaveSlot;

typedef struct {
    AccountUid uid;
    char nickname[64];
} Profile;

typedef void (*SaveProgressFn)(const char* label, uint64_t cur, uint64_t total);

int  savefs_titles(TitleEntry* out, int max);
SaveSlot savefs_find_save(uint64_t app_id, const AccountUid* uid);
int  savefs_profiles(Profile* out, int max);
int  savefs_mount(const SaveSlot* slot);
int  savefs_unmount(bool commit);
int  savefs_backup(const SaveSlot* slot, const char* dest_dir, SaveProgressFn fn);
int  savefs_restore(const SaveSlot* slot, const char* backup_dir, SaveProgressFn fn);
int  savefs_verify(const SaveSlot* slot, const char* backup_dir, int* mismatch_count, SaveProgressFn fn);
int  savefs_nx2flow_path(uint64_t app_id, const AccountUid* uid, char* out, size_t cap);
int  savefs_nx2flow_dest(uint64_t app_id, const AccountUid* uid, char* out, size_t cap, bool create);
int  savefs_nx2flow_backup(uint64_t app_id, const AccountUid* uid, const char* dest_dir, SaveProgressFn fn);
int  savefs_nx2flow_restore(uint64_t app_id, const AccountUid* uid, const char* backup_dir, SaveProgressFn fn);
int  savefs_nx2flow_verify(uint64_t app_id, const AccountUid* uid, const char* backup_dir, int* mismatch_count, SaveProgressFn fn);
bool savefs_control_data(uint64_t id, NsApplicationControlData* out, uint64_t* actual_out);
uint64_t savefs_dir_size(const char* dir, int* file_count);
void savefs_uid_hex(const AccountUid* uid, char* out, size_t cap);

#endif
