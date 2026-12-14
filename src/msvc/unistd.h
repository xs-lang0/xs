/* the part of it the source uses, for Microsoft's compiler */
#ifndef XS_MSVC_UNISTD_H
#define XS_MSVC_UNISTD_H
#include <io.h>
#include <direct.h>
#include <process.h>
#include <stdlib.h>
#ifndef F_OK
#  define F_OK 0
#  define X_OK 0   /* asking for execute is an error there; existing has to do */
#  define W_OK 2
#  define R_OK 4
#endif
#ifndef STDIN_FILENO
#  define STDIN_FILENO  0
#  define STDOUT_FILENO 1
#  define STDERR_FILENO 2
#endif
#ifndef PATH_MAX
#  define PATH_MAX 260
#endif
#endif
