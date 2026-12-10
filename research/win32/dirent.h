#pragma once
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
struct dirent { char d_name[MAX_PATH]; };
typedef struct { HANDLE h; WIN32_FIND_DATAA data; struct dirent entry; int first; } DIR;
static inline DIR *opendir(const char *path) {
    char pattern[4096];
    int n = snprintf(pattern, sizeof pattern, "%s/*", path);
    if (n < 0 || (size_t)n >= sizeof pattern) { errno = ENAMETOOLONG; return NULL; }
    DIR *d = malloc(sizeof *d);
    if (!d) return NULL;
    d->h = FindFirstFileA(pattern, &d->data);
    if (d->h == INVALID_HANDLE_VALUE) { free(d); errno = ENOENT; return NULL; }
    d->first = 1;
    return d;
}
static inline struct dirent *readdir(DIR *d) {
    if (!d->first && !FindNextFileA(d->h, &d->data)) return NULL;
    d->first = 0;
    memcpy(d->entry.d_name, d->data.cFileName, sizeof d->entry.d_name);
    return &d->entry;
}
static inline int closedir(DIR *d) { FindClose(d->h); free(d); return 0; }
