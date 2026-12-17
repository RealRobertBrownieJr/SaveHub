#ifndef SAVEHUB_WEBUI_H
#define SAVEHUB_WEBUI_H

#include <stdbool.h>
#include <stddef.h>

int  webui_init(void);
void webui_poll(void);
void webui_shutdown(void);
bool webui_get_url(char* out, size_t cap);

#endif
