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
#include <ctype.h>
#include <zlib.h>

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

/* Newer NACP format (TitlesDataFormat == 1, offset 0x3215) stores all 32
 * language entries as a raw DEFLATE blob at the start of the NACP. */
static int g_nacp_dumps = 0;

static bool compressed_nacp_name(NacpStruct* n, char* out, size_t cap)
{
    const unsigned char* raw = (const unsigned char*)n;
    if (raw[0x3215] != 1) return false;
    unsigned csize = (unsigned)raw[0] | ((unsigned)raw[1] << 8);
    if (csize == 0 || 2u + csize > 0x3000u) {
        sh_log("nacp: bad compressed size %u flag=%u", csize, raw[0x3215]);
        return false;
    }
    static NacpLanguageEntry entries[32];
    memset(entries, 0, sizeof entries);
    z_stream zs;
    memset(&zs, 0, sizeof zs);
    if (inflateInit2(&zs, -15) != Z_OK) return false;
    zs.next_in = (Bytef*)(raw + 2);
    zs.avail_in = csize;
    zs.next_out = (Bytef*)entries;
    zs.avail_out = sizeof entries;
    int ret = inflate(&zs, Z_FINISH);
    inflateEnd(&zs);
    if (ret != Z_STREAM_END && ret != Z_OK && ret != Z_BUF_ERROR) {
        sh_log("nacp: inflate failed ret=%d csize=%u", ret, csize);
        if (g_nacp_dumps < 3) {
            g_nacp_dumps++;
            char dp[600];
            snprintf(dp, sizeof dp, SH_ROOT "/nacp_fail_%d.bin", g_nacp_dumps);
            FILE* f = fopen(dp, "wb");
            if (f) { fwrite(raw, 1, 0x4000, f); fclose(f); }
        }
        return false;
    }
    char rn[0x201];
    for (int i = 0; i < 32; i++) {
        if (!entries[i].name[0]) continue;
        memcpy(rn, entries[i].name, 0x200);
        rn[0x200] = 0;
        sanitize_utf8(rn, out, cap);
        if (out[0]) return true;
    }
    return false;
}

/* Switch 2 titles are refused by the old nsGetApplicationControlData (0x5010);
 * the newer call with flag1=1 answers for them. Fall back through all sources. */
bool savefs_control_data(u64 id, NsApplicationControlData* out, u64* actual_out)
{
    memset(out, 0, sizeof *out);
    u64 actual = 0;
    u32 unk = 0;
    Result rc = nsGetApplicationControlData2(NsApplicationControlSource_Storage, id, out,
                                             sizeof(NsApplicationControlData), 1, 0, &actual, &unk);
    if (R_FAILED(rc)) {
        actual = 0;
        rc = nsGetApplicationControlData(NsApplicationControlSource_Storage, id, out,
                                         sizeof(NsApplicationControlData), &actual);
    }
    if (R_FAILED(rc)) {
        actual = 0;
        rc = nsGetApplicationControlData2(NsApplicationControlSource_CacheOnly, id, out,
                                          sizeof(NsApplicationControlData), 1, 0, &actual, &unk);
    }
    if (R_FAILED(rc)) return false;
    if (actual_out) *actual_out = actual;
    return true;
}

static const char* pick_name(NacpStruct* n)
{
    if (((const unsigned char*)n)[0x3215] == 1) return "";
    NacpLanguageEntry* le = NULL;
    if (R_SUCCEEDED(nacpGetLanguageEntry(n, &le)) && le && le->name[0]) return le->name;
#ifdef __SWITCH2__
    for (int i = 0; i < 16; i++) if (n->lang_data.lang[i].name[0]) return n->lang_data.lang[i].name;
#else
    for (int i = 0; i < 16; i++) if (n->lang[i].name[0]) return n->lang[i].name;
#endif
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

static bool is_classics_title(const char* name)
{
    if (!name || !name[0]) return false;
    char lower[160];
    size_t n = strlen(name);
    if (n >= sizeof lower) n = sizeof lower - 1;
    for (size_t i = 0; i < n; i++) lower[i] = (char)tolower((unsigned char)name[i]);
    lower[n] = 0;
    return strstr(lower, "nintendo classics") != NULL || strstr(lower, "nintendo classic") != NULL;
}

static int cmp_title_alpha(const void* a, const void* b)
{
    const TitleEntry* x = (const TitleEntry*)a;
    const TitleEntry* y = (const TitleEntry*)b;
    return strcasecmp(x->name, y->name);
}

static void nx2flow_trim_line(char* s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
}

/* Merge /nx2-flow/games/<dir>/info.txt names into the title list. This both
 * fills in names NACP failed to provide and adds LayeredFS-only games that may
 * not appear in nsListApplicationRecord. */
static void nx2flow_merge_games(TitleEntry* out, int* count, int max)
{
    DIR* d = opendir("sdmc:/nx2-flow/games");
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) != NULL && *count < max) {
        if (e->d_name[0] == '.') continue;
        char ipath[700];
        snprintf(ipath, sizeof ipath, "sdmc:/nx2-flow/games/%s/info.txt", e->d_name);
        FILE* f = fopen(ipath, "rb");
        if (!f) continue;
        char tid[24] = "", title[300] = "", ver[96] = "";
        char line[768];
        while (fgets(line, sizeof line, f)) {
            nx2flow_trim_line(line);
            if (!strncmp(line, "title_id=", 9)) sh_strcpy(tid, sizeof tid, line + 9);
            else if (!strncmp(line, "title=", 6)) sh_strcpy(title, sizeof title, line + 6);
            else if (!strncmp(line, "version=", 8)) sh_strcpy(ver, sizeof ver, line + 8);
        }
        fclose(f);
        if (strlen(tid) != 16) continue;
        bool hexok = true;
        for (int i = 0; i < 16; i++) {
            char c = (char)tolower((unsigned char)tid[i]);
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) { hexok = false; break; }
            tid[i] = c;
        }
        if (!hexok || !title[0]) continue;
        char nm[300];
        sanitize_utf8(title, nm, sizeof nm);
        if (!nm[0]) continue;
        char vv[96] = "";
        if (ver[0]) sanitize_utf8(ver, vv, sizeof vv);
        int found = -1;
        for (int i = 0; i < *count; i++) if (!strcmp(out[i].id, tid)) { found = i; break; }
        if (found >= 0) {
            sh_strcpy(out[found].name, sizeof out[found].name, nm);
            if (!out[found].version[0] && vv[0]) sh_strcpy(out[found].version, sizeof out[found].version, vv);
        } else {
            TitleEntry* t = &out[*count];
            memset(t, 0, sizeof *t);
            sh_strcpy(t->id, sizeof t->id, tid);
            sh_strcpy(t->name, sizeof t->name, nm);
            sh_strcpy(t->version, sizeof t->version, vv);
            SaveSlot sl = savefs_find_save(strtoull(tid, NULL, 16), NULL);
            t->has_save = sl.valid;
            t->save_size = sl.valid ? sl.size : 0;
            (*count)++;
        }
    }
    closedir(d);
}

static bool lookup_title_info(u64 id, char* name, size_t name_cap, char* ver, size_t ver_cap)
{
    if (!g_acd) g_acd = (NsApplicationControlData*)malloc(sizeof(NsApplicationControlData));
    if (!g_acd) return false;
    if (!savefs_control_data(id, g_acd, NULL)) {
        sh_log("title %016llx: control data failed", (unsigned long long)id);
        return false;
    }
    name[0] = 0;
    if (!compressed_nacp_name(&g_acd->nacp, name, name_cap)) {
        sanitize_utf8(pick_name(&g_acd->nacp), name, name_cap);
    }
    if (ver && ver_cap) {
        ver[0] = 0;
        sanitize_utf8(g_acd->nacp.display_version, ver, ver_cap);
    }
    return name[0] != 0;
}

static void add_title_if_new(TitleEntry* out, int* count, int max, u64 id)
{
    if (id == 0 || *count >= max) return;
    for (int i = 0; i < *count; i++) {
        if (strtoull(out[i].id, NULL, 16) == id) return;
    }
    char nm[512] = "", ver[32] = "";
    if (!lookup_title_info(id, nm, sizeof nm, ver, sizeof ver)) {
        sh_log("title %016llx: no name", (unsigned long long)id);
        return;
    }
    TitleEntry* t = &out[*count];
    memset(t, 0, sizeof *t);
    snprintf(t->id, sizeof t->id, "%016llx", (unsigned long long)id);
    sh_strcpy(t->name, sizeof t->name, nm);
    sh_strcpy(t->version, sizeof t->version, ver);
    SaveSlot sl = savefs_find_save(id, NULL);
    t->has_save = sl.valid;
    t->save_size = sl.valid ? sl.size : 0;
    (*count)++;
}

int savefs_titles(TitleEntry* out, int max)
{
    if (!g_acd) g_acd = (NsApplicationControlData*)malloc(sizeof(NsApplicationControlData));
    if (!g_acd) return -1;
    static NsApplicationRecord recs[64];
    int count = 0;
    int rec_count = 0;
    s32 offset = 0;
    for (;;) {
        s32 got = 0;
        Result rc = nsListApplicationRecord(recs, 64, offset, &got);
        if (R_FAILED(rc) || got <= 0) break;
        for (s32 i = 0; i < got && count < max; i++) {
            u64 id = recs[i].application_id;
            if (id == 0) continue;
            rec_count++;
            add_title_if_new(out, &count, max, id);
        }
        offset += got;
        if (got < 64) break;
    }
    /* Checkpoint-style: any title that owns save data on this console is also
     * listed, even when it is missing from nsListApplicationRecord (virtual
     * game cards, recently deleted games, etc.). */
    static FsSaveDataInfo sinfos[512];
    int sn = read_all_infos(sinfos, 512);
    int save_added = 0;
    for (int i = 0; i < sn && count < max; i++) {
        const FsSaveDataInfo* s = &sinfos[i];
        if (s->application_id == 0) continue;
        if (s->save_data_type == FsSaveDataType_System) continue;
        uint64_t before = (uint64_t)count;
        add_title_if_new(out, &count, max, s->application_id);
        if ((uint64_t)count > before) save_added++;
    }
    nx2flow_merge_games(out, &count, max);
    int w = 0;
    for (int i = 0; i < count; i++) {
        if (!out[i].name[0] || is_classics_title(out[i].name)) continue;
        if (w != i) out[w] = out[i];
        w++;
    }
    count = w;
    if (count > 1) qsort(out, (size_t)count, sizeof(TitleEntry), cmp_title_alpha);
    sh_log("titles: recs=%d save_only=%d final=%d", rec_count, save_added, count);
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
    bool ro_fallback = false;
    if (slot->type == FsSaveDataType_System || slot->type == FsSaveDataType_SystemBcat) {
        rc = fsOpenSaveDataFileSystemBySystemSaveDataId(&fs, (FsSaveDataSpaceId)slot->space, &attr);
    } else {
        rc = fsOpenSaveDataFileSystem(&fs, (FsSaveDataSpaceId)slot->space, &attr);
        if (R_FAILED(rc)) {
            sh_log("savefs_mount: rw open failed rc=%08x, trying read-only", rc);
            ro_fallback = true;
            rc = fsOpenReadOnlySaveDataFileSystem(&fs, (FsSaveDataSpaceId)slot->space, &attr);
        }
    }
    if (R_FAILED(rc)) { sh_log("savefs_mount: open failed rc=%08x", rc); return -1; }
    if (fsdevMountDevice(SAVE_DEV, fs) < 0) { sh_log("savefs_mount: mount failed"); fsFsClose(&fs); return -2; }
    sh_log("savefs_mount: ok ro_fallback=%d type=%d space=%d size=%llu", (int)ro_fallback,
           (int)slot->type, (int)slot->space, (unsigned long long)slot->size);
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

static u64 g_commit_limit = 4 * 1024 * 1024;

static int save_dev_commit(void)
{
    Result r = fsdevCommitDevice(SAVE_DEV);
    if (R_FAILED(r)) {
        sh_log("save_dev_commit: failed rc=%08x", (u32)r);
        return -1;
    }
    return 0;
}

static int copy_in_rec(const char* src_dir, const char* dst_dir, SaveProgressFn fn, uint64_t* cur, uint64_t total, int depth)
{
    if (depth > 24) return -1;
    bool is_save = (strncmp(dst_dir, "save:", 5) == 0);
    DIR* d = opendir(src_dir);
    if (!d) return -1;
    struct dirent* e;
    int rc = 0;
    while (rc == 0 && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (depth == 0 && !strcmp(e->d_name, "meta.json")) continue;
        char sp[600], dp[600];
        snprintf(sp, sizeof sp, "%s/%s", src_dir, e->d_name);
        snprintf(dp, sizeof dp, "%s/%s", dst_dir, e->d_name);
        struct stat st;
        if (stat(sp, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (mkdir(dp, 0777) != 0 && errno != EEXIST) {
                sh_log("copy_in_rec: mkdir failed path=%s errno=%d (%s)", dp, errno, strerror(errno));
            }
            rc = copy_in_rec(sp, dp, fn, cur, total, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            if (fn) fn(e->d_name, *cur, total);
            char parent[600];
            sh_strcpy(parent, sizeof parent, dp);
            char* slash = strrchr(parent, '/');
            if (slash) { *slash = 0; sh_mkdir_p(parent); }
            FILE* in = fopen(sp, "rb");
            if (!in) { sh_log("copy_in_rec: open src failed path=%s errno=%d", sp, errno); rc = -1; break; }
            FILE* out = fopen(dp, "wb");
            if (!out) { sh_log("copy_in_rec: open dst failed path=%s errno=%d (%s)", dp, errno, strerror(errno)); fclose(in); rc = -1; break; }
            char buf[64 * 1024];
            size_t n;
            uint64_t written = 0, pending = 0;
            while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
                /* The save filesystem journal only holds a limited amount of
                 * uncommitted writes; commit partway through large files. */
                if (is_save && g_commit_limit && pending + n > g_commit_limit) {
                    if (fclose(out) != 0) {
                        sh_log("copy_in_rec: fclose before mid-file commit failed path=%s errno=%d", dp, errno);
                        out = NULL; rc = -1; break;
                    }
                    if (save_dev_commit() != 0) { out = NULL; rc = -1; break; }
                    out = fopen(dp, "ab");
                    if (!out) { sh_log("copy_in_rec: reopen after commit failed path=%s errno=%d", dp, errno); rc = -1; break; }
                    pending = 0;
                }
                if (fwrite(buf, 1, n, out) != n) {
                    sh_log("copy_in_rec: fwrite failed path=%s want=%u wrote=%llu errno=%d (%s)", dp,
                           (unsigned)n, (unsigned long long)written, errno, strerror(errno));
                    rc = -1; break;
                }
                written += n;
                pending += n;
                *cur += n;
                if (fn) fn(e->d_name, *cur, total);
            }
            if (ferror(in)) { sh_log("copy_in_rec: read error src=%s errno=%d", sp, errno); rc = -1; }
            fclose(in);
            if (out) {
                if (fclose(out) != 0) { sh_log("copy_in_rec: fclose dst failed path=%s errno=%d (%s)", dp, errno, strerror(errno)); rc = -1; }
                else if (is_save && rc == 0 && save_dev_commit() != 0) rc = -1;
            }
        }
    }
    closedir(d);
    return rc;
}

int savefs_restore(const SaveSlot* slot, const char* backup_dir, SaveProgressFn fn)
{
    u64 journal = 0;
    FsSaveDataExtraData extra;
    memset(&extra, 0, sizeof extra);
    if (R_SUCCEEDED(fsReadSaveDataFileSystemExtraDataBySaveDataSpaceId(&extra, sizeof extra, (FsSaveDataSpaceId)slot->space, slot->save_id))) {
        journal = (u64)extra.journal_size;
        sh_log("savefs_restore: extra data_size=%lld journal=%llu", (long long)extra.data_size, (unsigned long long)journal);
    } else {
        sh_log("savefs_restore: could not read save extra data");
    }
    if (savefs_mount(slot) != 0) return -2;

    /* Wipe the existing save first and commit the wipe on its own, like
     * Checkpoint does, so stale files don't linger and free space is available. */
    FsFileSystem* fs = fsdevGetDeviceFileSystem(SAVE_DEV);
    if (fs) {
        Result cr = fsFsCleanDirectoryRecursively(fs, "/");
        if (R_FAILED(cr)) {
            sh_log("savefs_restore: clear save failed rc=%08x", (u32)cr);
            savefs_unmount(false);
            return -3;
        }
        if (save_dev_commit() != 0) { savefs_unmount(false); return -3; }
    }

    g_commit_limit = journal > 0x100000 ? journal - 0x100000 : (journal ? journal : 4 * 1024 * 1024);
    sh_log("savefs_restore: commit limit=%llu", (unsigned long long)g_commit_limit);

    uint64_t total = savefs_dir_size(backup_dir, NULL);
    uint64_t cur = 0;
    int rc = copy_in_rec(backup_dir, "save:/", fn, &cur, total, 0);
    sh_log("savefs_restore: src=%s total=%llu copied=%llu copy_rc=%d", backup_dir,
           (unsigned long long)total, (unsigned long long)cur, rc);
    int crc = savefs_unmount(true);
    if (rc != 0) return -3;
    if (crc != 0) { sh_log("savefs_restore: commit failed crc=%d", crc); return -4; }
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
        if (depth == 0 && !strcmp(e->d_name, "meta.json")) continue;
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

static uint64_t dir_size_rec(const char* dir, int* files)
{
    uint64_t total = 0;
    DIR* d = opendir(dir);
    if (!d) return 0;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[600];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) total += dir_size_rec(p, files);
        else if (S_ISREG(st.st_mode)) { total += (uint64_t)st.st_size; if (files) (*files)++; }
    }
    closedir(d);
    return total;
}

uint64_t savefs_dir_size(const char* dir, int* file_count)
{
    int files = 0;
    uint64_t total = dir_size_rec(dir, &files);
    if (file_count) *file_count = files;
    return total;
}

static bool nx2flow_dir_has_files(const char* dir)
{
    if (!sh_dir_exists(dir)) return false;
    int files = 0;
    savefs_dir_size(dir, &files);
    return files > 0;
}

int savefs_nx2flow_path(uint64_t app_id, const AccountUid* uid, char* out, size_t cap)
{
    char base[80], p[600];
    snprintf(base, sizeof base, "sdmc:/nx2-flow/%016llx", (unsigned long long)app_id);
    if (uid) {
        /* nx2-flow names profile save dirs as uid[1] followed by uid[0]. */
        snprintf(p, sizeof p, "%s/lfs-save/%016llx%016llx", base,
                 (unsigned long long)uid->uid[1], (unsigned long long)uid->uid[0]);
        if (nx2flow_dir_has_files(p)) {
            sh_strcpy(out, cap, p);
            return 0;
        }
    }
    char lfs[600];
    snprintf(lfs, sizeof lfs, "%s/lfs-save", base);
    DIR* d = opendir(lfs);
    if (d) {
        struct dirent* e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.') continue;
            snprintf(p, sizeof p, "%s/%s", lfs, e->d_name);
            if (nx2flow_dir_has_files(p)) {
                sh_strcpy(out, cap, p);
                closedir(d);
                return 0;
            }
        }
        closedir(d);
    }
    snprintf(p, sizeof p, "%s/save", base);
    if (nx2flow_dir_has_files(p)) {
        sh_strcpy(out, cap, p);
        return 0;
    }
    return -1;
}

/* Resolve the nx2-flow destination directory for this profile.
 * Existing saves are reused; when create is true and the nx2-flow game folder
 * exists, the canonical lfs-save/<uid1><uid0> directory is created. */
int savefs_nx2flow_dest(uint64_t app_id, const AccountUid* uid, char* out, size_t cap, bool create)
{
    char base[80], p[600];
    snprintf(base, sizeof base, "sdmc:/nx2-flow/%016llx", (unsigned long long)app_id);
    if (uid) {
        snprintf(p, sizeof p, "%s/lfs-save/%016llx%016llx", base,
                 (unsigned long long)uid->uid[1], (unsigned long long)uid->uid[0]);
        if (sh_dir_exists(p) || sh_dir_exists(base)) {
            if (create) sh_mkdir_p(p);
            sh_strcpy(out, cap, p);
            return 0;
        }
    }
    return savefs_nx2flow_path(app_id, uid, out, cap);
}

int savefs_nx2flow_backup(uint64_t app_id, const AccountUid* uid, const char* dest_dir, SaveProgressFn fn)
{
    char src[600];
    if (savefs_nx2flow_path(app_id, uid, src, sizeof src) != 0) return -2;
    if (sh_mkdir_p(dest_dir) != 0) return -1;
    uint64_t total = savefs_dir_size(src, NULL);
    uint64_t cur = 0;
    int rc = copy_out_rec(src, dest_dir, fn, &cur, total, 0);
    return rc == 0 ? 0 : -3;
}

int savefs_nx2flow_restore(uint64_t app_id, const AccountUid* uid, const char* backup_dir, SaveProgressFn fn)
{
    char dst[600];
    if (savefs_nx2flow_dest(app_id, uid, dst, sizeof dst, true) != 0) return -2;
    if (sh_mkdir_p(dst) != 0) return -1;
    uint64_t total = savefs_dir_size(backup_dir, NULL);
    uint64_t cur = 0;
    int rc = copy_in_rec(backup_dir, dst, fn, &cur, total, 0);
    return rc == 0 ? 0 : -3;
}

int savefs_nx2flow_verify(uint64_t app_id, const AccountUid* uid, const char* backup_dir, int* mismatch_count, SaveProgressFn fn)
{
    if (mismatch_count) *mismatch_count = 0;
    char dst[600];
    if (savefs_nx2flow_dest(app_id, uid, dst, sizeof dst, true) != 0) return -2;
    uint64_t total = savefs_dir_size(backup_dir, NULL);
    uint64_t cur = 0;
    int mism = 0;
    int rc = verify_rec(backup_dir, dst, &mism, fn, &cur, total, 0);
    if (mismatch_count) *mismatch_count = mism;
    if (rc != 0) return -1;
    return mism == 0 ? 0 : 1;
}
