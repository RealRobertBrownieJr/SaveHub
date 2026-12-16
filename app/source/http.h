#ifndef SAVEHUB_HTTP_H
#define SAVEHUB_HTTP_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef void (*HttpProgressFn)(uint64_t cur, uint64_t total);

/* Perform an HTTP request. Body in: memory (or file if body_file != NULL).
 * Response body stored in *resp (malloc'd, NUL terminated) when resp != NULL.
 * Returns 0 if an HTTP response was received, negative on transport error. */
int http_request(const char* method, const char* path, bool auth,
                 const char* content_type, const uint8_t* body, size_t body_len,
                 const char* body_file, const char* sha256_header,
                 int* status_out, char** resp_out, size_t* resp_len_out, size_t resp_cap);

int http_download(const char* path, const char* dest_path, HttpProgressFn fn, int* status_out);
void http_set_upload_progress(HttpProgressFn fn);
int http_get(const char* path, bool auth, char** resp_out, int* status_out);
int http_post_json(const char* path, bool auth, const char* json, char** resp_out, int* status_out);
int http_put_bytes(const char* path, bool auth, const char* content_type,
                   const uint8_t* body, size_t len, const char* sha256_header,
                   char** resp_out, int* status_out);

#endif
