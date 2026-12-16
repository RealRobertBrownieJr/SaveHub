#include "ziputil.h"
#include "common.h"
#include <minizip/zip.h>
#include <minizip/unzip.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#define ZIP_MAX_ENTRIES 4000
#define ZIP_MAX_UNPACKED (256ULL * 1024 * 1024)
#define ZIP_MAX_NAME 240

static void zip_err(ZipStats* out, const char* msg)
{
    if (out) sh_strcpy(out->error, sizeof out->error, msg);
}

static int add_file(zipFile zf, const char* abs, const char* rel, ZipStats* st)
{
    FILE* f = fopen(abs, "rb");
    if (!f) return -1;
    zip_fileinfo zi;
    memset(&zi, 0, sizeof zi);
    zi.external_fa = 0;
    if (zipOpenNewFileInZip(zf, rel, &zi, NULL, 0, NULL, 0, NULL, Z_DEFLATED, Z_DEFAULT_COMPRESSION) != ZIP_OK) {
        fclose(f);
        return -1;
    }
    char buf[64 * 1024];
    size_t n;
    int rc = 0;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        if (zipWriteInFileInZip(zf, buf, (unsigned)n) != ZIP_OK) { rc = -1; break; }
        st->unpacked_size += n;
        if (st->unpacked_size > ZIP_MAX_UNPACKED) { zip_err(st, "archive exceeds unpacked size limit"); rc = -1; break; }
    }
    if (zipCloseFileInZip(zf) != ZIP_OK) rc = -1;
    fclose(f);
    if (rc == 0) st->file_count++;
    return rc;
}

static int pack_walk(zipFile zf, const char* root, const char* sub, ZipStats* st, int depth)
{
    if (depth > 24) { zip_err(st, "directory nesting too deep"); return -1; }
    char dirpath[512];
    if (sub[0]) snprintf(dirpath, sizeof dirpath, "%s/%s", root, sub);
    else sh_strcpy(dirpath, sizeof dirpath, root);
    DIR* d = opendir(dirpath);
    if (!d) { zip_err(st, "cannot open directory for packing"); return -1; }
    struct dirent* e;
    int rc = 0;
    while (rc == 0 && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (depth == 0 && !strcmp(e->d_name, "meta.json")) continue;
        if (st->file_count >= ZIP_MAX_ENTRIES) { zip_err(st, "too many files"); rc = -1; break; }
        char rel[512], abs[768];
        if (sub[0]) snprintf(rel, sizeof rel, "%s/%s", sub, e->d_name);
        else sh_strcpy(rel, sizeof rel, e->d_name);
        snprintf(abs, sizeof abs, "%s/%s", root, rel);
        struct stat s;
        if (stat(abs, &s) != 0) continue;
        if (S_ISDIR(s.st_mode)) {
            rc = pack_walk(zf, root, rel, st, depth + 1);
        } else if (S_ISREG(s.st_mode)) {
            if (strlen(rel) > ZIP_MAX_NAME) { zip_err(st, "file name too long"); rc = -1; break; }
            rc = add_file(zf, abs, rel, st);
            if (rc != 0 && !st->error[0]) zip_err(st, "failed writing zip entry");
        }
    }
    closedir(d);
    return rc;
}

int zip_pack_dir(const char* dir, const char* zip_path, ZipStats* out)
{
    ZipStats st;
    memset(&st, 0, sizeof st);
    char parent[512];
    sh_strcpy(parent, sizeof parent, zip_path);
    char* slash = strrchr(parent, '/');
    if (slash) { *slash = 0; sh_mkdir_p(parent); }
    zipFile zf = zipOpen(zip_path, APPEND_STATUS_CREATE);
    if (!zf) { zip_err(&st, "cannot create zip file"); if (out) *out = st; return -1; }
    int rc = pack_walk(zf, dir, "", &st, 0);
    if (rc == 0 && st.file_count == 0) { zip_err(&st, "nothing to pack"); rc = -1; }
    if (zipClose(zf, NULL) != ZIP_OK && rc == 0) { zip_err(&st, "failed closing zip"); rc = -1; }
    if (rc != 0) unlink(zip_path);
    if (out) *out = st;
    return rc;
}

/* Reject absolute paths, drive letters, traversal, NULs, overly long names. */
static int entry_name_ok(const char* name, char* norm, size_t cap)
{
    size_t n = strlen(name);
    if (n == 0 || n > ZIP_MAX_NAME) return 0;
    if (strchr(name, '\\')) return 0;
    if (name[0] == '/') return 0;
    if (strchr(name, ':')) return 0;
    /* tokenize on / */
    const char* p = name;
    while (*p) {
        const char* s = p;
        while (*p && *p != '/') p++;
        size_t len = (size_t)(p - s);
        if (len == 0) { if (*p == 0) break; return 0; } /* empty segment e.g. // */
        if (len == 2 && s[0] == '.' && s[1] == '.') return 0;
        if (len == 1 && s[0] == '.') return 0;
        if (*p == '/') p++;
    }
    sh_strcpy(norm, cap, name);
    size_t l = strlen(norm);
    while (l > 0 && norm[l - 1] == '/') norm[--l] = 0;
    return l > 0;
}

int zip_validate(const char* zip_path, ZipStats* out)
{
    ZipStats st;
    memset(&st, 0, sizeof st);
    unzFile uf = unzOpen64(zip_path);
    if (!uf) { zip_err(&st, "not a valid zip archive"); if (out) *out = st; return -1; }
    int rc = unzGoToFirstFile(uf);
    while (rc == UNZ_OK) {
        unz_file_info64 fi;
        char name[512];
        if (unzGetCurrentFileInfo64(uf, &fi, name, sizeof name, NULL, 0, NULL, 0) != UNZ_OK) {
            zip_err(&st, "corrupt zip entry header"); break;
        }
        st.entry_count++;
        if (st.entry_count > ZIP_MAX_ENTRIES) { zip_err(&st, "too many entries"); break; }
        if (fi.flag & 0x1) { zip_err(&st, "encrypted entries rejected"); break; }
        char norm[512];
        if (!entry_name_ok(name, norm, sizeof norm)) { zip_err(&st, "unsafe path in archive"); break; }
        st.unpacked_size += fi.uncompressed_size;
        if (st.unpacked_size > ZIP_MAX_UNPACKED) { zip_err(&st, "archive too large unpacked"); break; }
        if (name[strlen(name) - 1] != '/') st.file_count++;
        rc = unzGoToNextFile(uf);
    }
    if (rc != UNZ_END_OF_LIST_OF_FILE && !st.error[0]) zip_err(&st, "corrupt archive");
    unzClose(uf);
    if (!st.error[0] && st.file_count == 0) zip_err(&st, "archive contains no files");
    if (out) *out = st;
    return st.error[0] ? -1 : 0;
}

int zip_extract_safe(const char* zip_path, const char* dest_dir, ZipStats* out)
{
    ZipStats st;
    memset(&st, 0, sizeof st);
    if (zip_validate(zip_path, &st) != 0) { if (out) *out = st; return -1; }
    memset(&st, 0, sizeof st);
    if (sh_mkdir_p(dest_dir) != 0) { zip_err(&st, "cannot create destination"); if (out) *out = st; return -1; }
    unzFile uf = unzOpen64(zip_path);
    if (!uf) { zip_err(&st, "cannot open zip"); if (out) *out = st; return -1; }
    int rc = unzGoToFirstFile(uf);
    int failed = 0;
    while (rc == UNZ_OK && !failed) {
        unz_file_info64 fi;
        char name[512];
        if (unzGetCurrentFileInfo64(uf, &fi, name, sizeof name, NULL, 0, NULL, 0) != UNZ_OK) {
            zip_err(&st, "corrupt entry"); failed = 1; break;
        }
        char norm[512];
        if (!entry_name_ok(name, norm, sizeof norm)) { zip_err(&st, "unsafe path"); failed = 1; break; }
        char full[768];
        snprintf(full, sizeof full, "%s/%s", dest_dir, norm);
        int is_dir = name[strlen(name) - 1] == '/';
        if (is_dir) {
            if (sh_mkdir_p(full) != 0) { zip_err(&st, "mkdir failed"); failed = 1; }
        } else {
            char parent[768];
            sh_strcpy(parent, sizeof parent, full);
            char* slash = strrchr(parent, '/');
            if (slash) { *slash = 0; if (parent[0]) sh_mkdir_p(parent); }
            if (unzOpenCurrentFile(uf) != UNZ_OK) { zip_err(&st, "cannot open entry"); failed = 1; break; }
            FILE* f = fopen(full, "wb");
            if (!f) { zip_err(&st, "cannot create file"); unzCloseCurrentFile(uf); failed = 1; break; }
            unsigned char buf[64 * 1024];
            int n;
            while ((n = unzReadCurrentFile(uf, buf, sizeof buf)) > 0) {
                if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) { zip_err(&st, "write failed"); failed = 1; break; }
                st.unpacked_size += (uint64_t)n;
                if (st.unpacked_size > ZIP_MAX_UNPACKED) { zip_err(&st, "archive too large unpacked"); failed = 1; break; }
            }
            if (n < 0 && !st.error[0]) { zip_err(&st, "read error in zip"); failed = 1; }
            fclose(f);
            unzCloseCurrentFile(uf);
            if (!failed) st.file_count++;
        }
        rc = unzGoToNextFile(uf);
    }
    unzClose(uf);
    if (!st.error[0] && st.file_count == 0) zip_err(&st, "no files extracted");
    if (out) *out = st;
    return st.error[0] ? -1 : 0;
}
