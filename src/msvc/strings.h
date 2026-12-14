/* for Microsoft's compiler, which has these under other names */
#ifndef XS_MSVC_STRINGS_H
#define XS_MSVC_STRINGS_H
#include <string.h>
#ifndef strcasecmp
#  define strcasecmp  _stricmp
#endif
#ifndef strncasecmp
#  define strncasecmp _strnicmp
#endif
#endif
