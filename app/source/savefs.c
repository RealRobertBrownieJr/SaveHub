#include "savefs.h"
#include "common.h"
#include "sha256.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

#define SAVE_DEV "save"

static bool g_mounted = false;

static NsApplicationControlData* g_acd = NULL;

static void sanitize_utf8(const char* in, char* out, size_t out_sz)
{
    size_t o = 0;
    const unsigned char* p = (const unsigned char*)in;
    if (out_sz == 0) return;
    while (*p && o + 1 < out_sz) {
        unsigned c = *p;
        if (c < 0x80) { out[o++] = (c < 0x20) ? ' ' : (char)c; p++; continue; }
        int len;
        if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        else { out[o++] = '?'; p++; continue; }
        bool ok = true;
        for (int i = 1; i < len; i++) if ((p[i] & 0xC0) != 0x80) { ok = false; break; }
        if (!ok) { out[o++] = '?'; p++; continue; }
        if (o + (size_t)len + 1 >= out_sz) break;
        for (int i = 0; i < len; i++) out[o++] = (char)p[i];
        p += len;
    }
    out[o] = 0;
}

static const char* pick_name(NacpStruct* n)
{
    NacpLanguageEntry* le = NULL;
    if (R_SUCCEEDED(nacpGetLanguageEntry(n, &le)) && le && le->name[0]) return le->name;
    for (int i = 0; i < 16; i++) if (n->lang_data.lang[i].name[0]) return n->lang_data.lang[i].name;
    return "";
}

static int read_all_infos(FsSaveDataInfo* infos, int cap)
{
    FsSaveDataInfoReader reader;
    if (R_FAILED(fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_All))) return -1;
    int total = 0;
    while (total < cap) {
        s64 got = 0;
        int want = cap - total;
        if (want > 32) want = 32;
        if (R_FAILED(fsSaveDataInfoReaderRead(&reader, infos + total, (size_t)want, &got))) break;
        if (got <= 0) break;
        total += (int)got;
        if (got < want) break;
    }
    fsSaveDataInfoReaderClose(&reader);
    return total;
}

SaveSlot savefs_find_save(uint64_t app_id, const AccountUid* uid)
{
    static FsSaveDataInfo infos[512];
    SaveSlot out;
    memset(&out, 0, sizeof out);
    int n = read_all_infos(infos, 512);
    for (int i = 0; i < n; i++) {
        const FsSaveDataInfo* s = &infos[i];
        if (s->application_id != app_id) continue;
        if (uid) {
            if (s->save_data_type == FsSaveDataType_Account) {
                if (memcmp(&s->uid, uid, sizeof(AccountUid)) != 0) continue;
            } else {
                /* device/system saves are not per-account; match when uid is the first profile only */
            }
        }
        if (out.valid) {
            /* prefer Account type and primary rank */
            if (!(s->save_data_type == FsSaveDataType_Account && s->save_data_rank == FsSaveDataRank_Primary)) continue;
        }
        out.app_id = s->application_id;
        out.uid = s->uid;
        out.save_id = s->save_data_id;
        out.system_save_id = s->system_save_data_id;
        out.type = s->save_data_type;
        out.rank = s->save_data_rank;
        out.space = s->save_data_space_id;
        out.size = s->size;
        out.valid = true;
    }
    return out;
}

int savefs_titles(TitleEntry* out, int max)
{
    if (!g_acd) g_acd = (NsApplicationControlData*)malloc(sizeof(NsApplicationControlData));
    if (!g_acd) return -1;
    static NsApplicationRecord recs[64];
    int count = 0;
    s32 offset = 0;
    for (;;) {
        s32 got = 0;
        Result rc = nsListApplicationRecord(recs, 64, offset, &got);
        if (R_FAILED(rc) || got <= 0) break;
        for (s32 i = 0; i < got && count < max; i++) {
            u64 id = recs[i].application_id;
            if (id == 0) continue;
            u64 actual = 0;
            rc = nsGetApplicationControlData(NsApplicationControlSource_Storage, id, g_acd, sizeof(NsApplicationControlData), &actual);
            if (R_FAILED(rc)) continue;
            char nm[512] = "";
            sanitize_utf8(pick_name(&g_acd->nacp), nm, sizeof nm);
            if (!nm[0]) continue;
            TitleEntry* t = &out[count];
            memset(t, 0, sizeof *t);
            snprintf(t->id, sizeof t->id, "%016llx", (unsigned long long)id);
            sh_strcpy(t->name, sizeof t->name, nm);
            sanitize_utf8(g_acd->nacp.display_version, t->version, sizeof t->version);
            SaveSlot sl = savefs_find_save(id, NULL);
            t->has_save = sl.valid;
            t->save_size = sl.valid ? sl.size : 0;
            count++;
        }
        offset += got;
        if (got < 64) break;
    }
    return count;
}

int savefs_profiles(Profile* out, int max)
{
    s32 total = 0;
    if (R_FAILED(accountGetUserCount(&total))) return 0;
    AccountUid uids[8];
    s32 actual = 0;
    if (R_FAILED(accountListAllUsers(uids, 8, &actual))) return 0;
    int count = 0;
    for (s32 i = 0; i < actual && count < max; i++) {
        AccountProfile profile;
        AccountProfileBase base;
        memset(&base, 0, sizeof base);
        out[count].uid = uids[i];
        sh_strcpy(out[count].nickname, sizeof out[count].nickname, "Player");
        if (R_SUCCEEDED(accountGetProfile(&profile, uids[i])) &&
            R_SUCCEEDED(accountProfileGet(&profile, NULL, &base))) {
            char nick[64];
            memcpy(nick, base.nickname, 32);
            nick[32] = 0;
            sanitize_utf8(nick, out[count].nickname, sizeof out[count].nickname);
            accountProfileClose(&profile);
        }
        count++;
    }
    return count;
}

void savefs_uid_hex(const AccountUid* uid, char* out, size_t cap)
{
    snprintf(out, cap, "%016llx%016llx", (unsigned long long)uid->uid[0], (unsigned long long)uid->uid[1]);
}

int savefs_mount(const SaveSlot* slot)
{
    if (g_mounted) savefs_unmount(false);
    FsSaveDataAttribute attr;
    memset(&attr, 0, sizeof attr);
    attr.application_id = slot->app_id;
    attr.uid = slot->uid;
    attr.system_save_data_id = slot->system_save_id;
    attr.save_data_type = (FsSaveDataType)slot->type;
    attr.save_data_rank = (FsSaveDataRank)slot->rank;
    attr.save_data_index = 0;
    FsFileSystem fs;
    Result rc;
    if (slot->type == FsSaveDataType_System || slot->type == FsSaveDataType_SystemBcat) {
        rc = fsOpenSaveDataFileSystemBySystemSaveDataId(&fs, (FsSaveDataSpaceId)slot->space, &attr);
    } else {
        rc = fsOpenSaveDataFileSystem(&fs, (FsSaveDataSpaceId)slot->space, &attr);
        if (R_FAILED(rc)) rc = fsOpenReadOnlySaveDataFileSystem(&fs, (FsSaveDataSpaceId)slot->space, &attr);
    }
    if (R_FAILED(rc)) return -1;
    if (fsdevMountDevice(SAVE_DEV, fs) < 0) { fsFsClose(&fs); return -2; }
    g_mounted = true;
    return 0;
}

int savefs_unmount(bool commit)
{
    if (!g_mounted) return 0;
    int rc = 0;
    if (commit) {
        if (R_FAILED(fsdevCommitDevice(SAVE_DEV))) rc = -3;
    }
    fsdevUnmountDevice(SAVE_DEV);
    g_mounted = false;
    return rc;
}

static int copy_out_rec(const char* src_dir, const char* dst_dir, SaveProgressFn fn, uint64_t* cur, uint64_t total, int depth)
{
    if (depth > 24) return -1;
    DIR* d = opendir(src_dir);
    if (!d) return -1;
    struct dirent* e;
    int rc = 0;
    while (rc == 0 && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char sp[600], dp[600];
        snprintf(sp, sizeof sp, "%s/%s", src_dir, e->d_name);
        snprintf(dp, sizeof dp, "%s/%s", dst_dir, e->d_name);
        struct stat st;
        if (stat(sp, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            sh_mkdir_p(dp);
            rc = copy_out_rec(sp, dp, fn, cur, total, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            if (fn) fn(e->d_name, *cur, total);
            rc = sh_copy_file(sp, dp);
            *cur += (uint64_t)st.st_size;
            if (fn) fn(e->d_name, *cur, total);
        }
    }
    closedir(d);
    return rc;
}

int savefs_backup(const SaveSlot* slot, const char* dest_dir, SaveProgressFn fn)
{
    if (sh_mkdir_p(dest_dir) != 0) return -1;
    if (savefs_mount(slot) != 0) return -2;
    uint64_t total = savefs_dir_size("save:/", NULL);
    uint64_t cur = 0;
    int rc = copy_out_rec("save:/", dest_dir, fn, &cur, total, 0);
    savefs_unmount(false);
    return rc == 0 ? 0 : -3;
}

static int copy_in_rec(const char* src_dir, const char* dst_dir, SaveProgressFn fn, uint64_t* cur, uint64_t total, int depth)
{
    if (depth > 24) return -1;
    DIR* d = opendir(src_dir);
    if (!d) return -1;
    struct dirent* e;
    int rc = 0;
    while (rc == 0 && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char sp[600], dp[600];
        snprintf(sp, sizeof sp, "%s/%s", src_dir, e->d_name);
        snprintf(dp, sizeof dp, "%s/%s", dst_dir, e->d_name);
        struct stat st;
        if (stat(sp, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            mkdir(dp, 0777);
            rc = copy_in_rec(sp, dp, fn, cur, total, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            if (fn) fn(e->d_name, *cur, total);
            char parent[600];
            sh_strcpy(parent, sizeof parent, dp);
            char* slash = strrchr(parent, '/');
            if (slash) { *slash = 0; sh_mkdir_p(parent); }
            FILE* in = fopen(sp, "rb");
            if (!in) { rc = -1; break; }
            FILE* out = fopen(dp, "wb");
            if (!out) { fclose(in); rc = -1; break; }
            char buf[64 * 1024];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
                if (fwrite(buf, 1, n, out) != n) { rc = -1; break; }
                *cur += n;
                if (fn) fn(e->d_name, *cur, total);
            }
            if (ferror(in)) rc = -1;
            fclose(in);
            if (fclose(out) != 0) rc = -1;
        }
    }
    closedir(d);
    return rc;
}

int savefs_restore(const SaveSlot* slot, const char* backup_dir, SaveProgressFn fn)
{
    if (savefs_mount(slot) != 0) return -2;
    uint64_t total = savefs_dir_size(backup_dir, NULL);
    uint64_t cur = 0;
    int rc = copy_in_rec(backup_dir, "save:/", fn, &cur, total, 0);
    int crc = savefs_unmount(true);
    if (rc != 0) return -3;
    if (crc != 0) return -4;
    return 0;
}

static int verify_rec(const char* backup_dir, const char* save_dir, int* mismatches, SaveProgressFn fn, uint64_t* cur, uint64_t total, int depth)
{
    if (depth > 24) return -1;
    DIR* d = opendir(backup_dir);
    if (!d) return -1;
    struct dirent* e;
    int rc = 0;
    while (rc == 0 && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char bp[600], sp[600];
        snprintf(bp, sizeof bp, "%s/%s", backup_dir, e->d_name);
        snprintf(sp, sizeof sp, "%s/%s", save_dir, e->d_name);
        struct stat st;
        if (stat(bp, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            rc = verify_rec(bp, sp, mismatches, fn, cur, total, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            if (fn) fn(e->d_name, *cur, total);
            char h1[65], h2[65];
            uint64_t s1 = 0, s2 = 0;
            if (sha256_file(bp, h1, &s1) != 0 || sha256_file(sp, h2, &s2) != 0 || s1 != s2 || strcmp(h1, h2) != 0) {
                (*mismatches)++;
            }
            *cur += (uint64_t)st.st_size;
            if (fn) fn(e->d_name, *cur, total);
        }
    }
    closedir(d);
    return rc;
}

int savefs_verify(const SaveSlot* slot, const char* backup_dir, int* mismatch_count, SaveProgressFn fn)
{
    if (mismatch_count) *mismatch_count = 0;
    if (savefs_mount(slot) != 0) return -2;
    uint64_t total = savefs_dir_size(backup_dir, NULL);
    uint64_t cur = 0;
    int mism = 0;
    int rc = verify_rec(backup_dir, "save:/", &mism, fn, &cur, total, 0);
    savefs_unmount(false);
    if (mismatch_count) *mismatch_count = mism;
    if (rc != 0) return -1;
    return mism == 0 ? 0 : 1;
}

uint64_t savefs_dir_size(const char* dir, int* file_count)
{
    uint64_t total = 0;
    int files = 0;
    DIR* d = opendir(dir);
    if (!d) { if (file_count) *file_count = 0; return 0; }
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[600];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) total += savefs_dir_size(p, file_count);
        else if (S_ISREG(st.st_mode)) { total += (uint64_t)st.st_size; files++; }
    }
    closedir(d);
    if (file_count) *file_count = files;
    return total;
}
