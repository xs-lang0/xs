#ifndef XS_GZIP_H
#define XS_GZIP_H

#include <stddef.h>

/* gzip (RFC 1952) in memory. Both return a malloc'd buffer, NULL on
   failure (or corrupt input for xs_gunzip). */
unsigned char *xs_gzip(const unsigned char *d, size_t n, size_t *out_len);
unsigned char *xs_gunzip(const unsigned char *d, size_t n, size_t *out_len);

#endif
