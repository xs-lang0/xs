/* opendir and friends over FindFirstFile, for Microsoft's compiler */
#ifndef XS_MSVC_DIRENT_H
#define XS_MSVC_DIRENT_H
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DT_UNKNOWN 0
#define DT_DIR     4
#define DT_REG     8

struct dirent { char d_name[MAX_PATH * 3]; unsigned char d_type; };
typedef struct {
    HANDLE h;
    WIN32_FIND_DATAA data;
    int first;
    struct dirent ent;
} DIR;

static inline DIR *opendir(const char *path) {
    size_t n = strlen(path);
    char *pat = (char *)malloc(n + 3);
    DIR *d = (DIR *)calloc(1, sizeof *d);
    if (!pat || !d) { free(pat); free(d); return NULL; }
    memcpy(pat, path, n);
    if (n > 0 && path[n - 1] != '/' && path[n - 1] != '\\') pat[n++] = '/';
    memcpy(pat + n, "*", 2);
    d->h = FindFirstFileA(pat, &d->data);
    free(pat);
    if (d->h == INVALID_HANDLE_VALUE) { free(d); return NULL; }
    d->first = 1;
    return d;
}

static inline struct dirent *readdir(DIR *d) {
    if (!d->first && !FindNextFileA(d->h, &d->data)) return NULL;
    d->first = 0;
    snprintf(d->ent.d_name, sizeof d->ent.d_name, "%s", d->data.cFileName);
    d->ent.d_type = d->data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? DT_DIR : DT_REG;
    return &d->ent;
}

static inline int closedir(DIR *d) {
    FindClose(d->h);
    free(d);
    return 0;
}
#endif
