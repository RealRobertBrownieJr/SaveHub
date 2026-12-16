#ifndef SAVEHUB_ZIPUTIL_H
#define SAVEHUB_ZIPUTIL_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint64_t unpacked_size;
    int file_count;
    int entry_count;
    char error[160];
} ZipStats;

int zip_pack_dir(const char* dir, const char* zip_path, ZipStats* out);
int zip_extract_safe(const char* zip_path, const char* dest_dir, ZipStats* out);
int zip_validate(const char* zip_path, ZipStats* out);

#endif
