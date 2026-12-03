#define _POSIX_C_SOURCE 200809L
#include "exe_run.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#endif

void xs_console_init(void) {
#ifdef _WIN32
    /* colour strings and diagnostics are ANSI escapes; consoles only
       interpret them once asked to */
    HANDLE hs[2] = { GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE) };
    for (int i = 0; i < 2; i++) {
        DWORD mode;
        if (hs[i] != INVALID_HANDLE_VALUE && GetConsoleMode(hs[i], &mode))
            SetConsoleMode(hs[i], mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
#endif
}

int xs_is_exe_path(const char *path) {
    size_t n = strlen(path);
    if (n < 5) return 0;
    const char *ext = path + n - 4;
    return ext[0] == '.' && tolower((unsigned char)ext[1]) == 'e' &&
           tolower((unsigned char)ext[2]) == 'x' && tolower((unsigned char)ext[3]) == 'e';
}

#ifdef _WIN32

/* quote one argument the way CommandLineToArgvW / the msvcrt parse it back */
static void append_arg(char **buf, size_t *len, size_t *cap, const char *s) {
    size_t need = *len + strlen(s) * 2 + 4;
    if (need > *cap) {
        while (*cap < need) *cap *= 2;
        *buf = realloc(*buf, *cap);
    }
    char *o = *buf + *len;
    if (*len) *o++ = ' ';
    int quote = *s == 0 || strpbrk(s, " \t\n\v\"") != NULL;
    if (!quote) {
        size_t k = strlen(s);
        memcpy(o, s, k);
        o += k;
    } else {
        *o++ = '"';
        for (const char *p = s;; p++) {
            size_t bs = 0;
            while (*p == '\\') { bs++; p++; }
            if (*p == 0) {
                for (size_t k = 0; k < bs * 2; k++) *o++ = '\\';
                break;
            }
            if (*p == '"') {
                for (size_t k = 0; k < bs * 2 + 1; k++) *o++ = '\\';
            } else {
                for (size_t k = 0; k < bs; k++) *o++ = '\\';
            }
            *o++ = *p;
        }
        *o++ = '"';
    }
    *o = 0;
    *len = (size_t)(o - *buf);
}

int xs_run_exe(const char *path, int argc, char **argv) {
    size_t len = 0, cap = 256;
    char *cmd = malloc(cap);
    cmd[0] = 0;
    append_arg(&cmd, &len, &cap, path);
    for (int i = 0; i < argc; i++) append_arg(&cmd, &len, &cap, argv[i]);

    /* a file next to us wins, otherwise let windows search PATH like a shell */
    DWORD attr = GetFileAttributesA(path);
    const char *app = attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY) ? path : NULL;

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    fflush(stdout);
    fflush(stderr);
    if (!CreateProcessA(app, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        DWORD err = GetLastError();
        free(cmd);
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
            fprintf(stderr, "xs: cannot find %s\n", path);
        else if (err == ERROR_BAD_EXE_FORMAT || err == ERROR_EXE_MACHINE_TYPE_MISMATCH)
            fprintf(stderr, "xs: %s is not a program this machine can run\n", path);
        else if (err == ERROR_ELEVATION_REQUIRED)
            fprintf(stderr, "xs: %s needs to run as administrator\n", path);
        else
            fprintf(stderr, "xs: cannot start %s (error %lu)\n", path, (unsigned long)err);
        return 1;
    }
    free(cmd);
    CloseHandle(pi.hThread);

    /* ctrl-c goes to the whole console; let the child decide what to do
       with it and keep waiting for its real exit code */
    SetConsoleCtrlHandler(NULL, TRUE);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (int)code;
}

#elif defined(__wasi__)

int xs_run_exe(const char *path, int argc, char **argv) {
    (void)argc; (void)argv;
    fprintf(stderr, "xs: cannot run %s here, there are no processes\n", path);
    return 1;
}

#else

static int find_in_path(const char *name, char *out, size_t outsz) {
    const char *p = getenv("PATH");
    if (!p) return 0;
    while (*p) {
        const char *e = strchr(p, ':');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n > 0 && n + strlen(name) + 2 <= outsz) {
            memcpy(out, p, n);
            out[n] = '/';
            strcpy(out + n + 1, name);
            if (access(out, X_OK) == 0) return 1;
        }
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

int xs_run_exe(const char *path, int argc, char **argv) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "xs: cannot find %s\n", path);
        return 1;
    }
    unsigned char magic[2] = {0, 0};
    size_t got = fread(magic, 1, 2, f);
    fclose(f);

    char **args = malloc(sizeof(char *) * (size_t)(argc + 3));
    int k = 0;
    fflush(stdout);
    fflush(stderr);

    if (got == 2 && magic[0] == 'M' && magic[1] == 'Z') {
        /* a windows program: only wine can run it on this system */
        static const char *wines[] = { "wine", "wine64" };
        char wine[4096];
        int found = 0;
        for (size_t i = 0; i < sizeof(wines) / sizeof(wines[0]) && !found; i++)
            found = find_in_path(wines[i], wine, sizeof(wine));
        if (!found) {
            fprintf(stderr, "xs: %s is a Windows program; install wine to run it on this system\n", path);
            free(args);
            return 1;
        }
        args[k++] = wine;
        args[k++] = (char *)path;
        for (int i = 0; i < argc; i++) args[k++] = argv[i];
        args[k] = NULL;
        execv(wine, args);
        fprintf(stderr, "xs: cannot start wine for %s: %s\n", path, strerror(errno));
        free(args);
        return 1;
    }

    /* a native program that happens to be called .exe (cross builds, mono
       launchers, scripts); a bare name would make execv search nothing, so
       keep it relative to here */
    char local[4096];
    const char *prog = path;
    if (!strchr(path, '/') && strlen(path) + 3 <= sizeof(local)) {
        snprintf(local, sizeof(local), "./%s", path);
        prog = local;
    }
    args[k++] = (char *)prog;
    for (int i = 0; i < argc; i++) args[k++] = argv[i];
    args[k] = NULL;
    execv(prog, args);
    int err = errno;
    if (err == EACCES)
        fprintf(stderr, "xs: %s is not executable (chmod +x it)\n", path);
    else if (err == ENOEXEC)
        fprintf(stderr, "xs: %s is not a program this machine can run\n", path);
    else
        fprintf(stderr, "xs: cannot start %s: %s\n", path, strerror(err));
    free(args);
    return 1;
}

#endif
