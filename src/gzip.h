#ifndef XS_GZIP_H
#define XS_GZIP_H

#include <stddef.h>
#include <stdint.h>

/* gzip (RFC 1952) in memory. Both return a malloc'd buffer, NULL on
   failure (or corrupt input for xs_gunzip). */
unsigned char *xs_gzip(const unsigned char *d, size_t n, size_t *out_len);
unsigned char *xs_gunzip(const unsigned char *d, size_t n, size_t *out_len);
/* the raw deflate stream (RFC 1951) inside those, for formats that wrap
   it their own way (PNG's zlib) */
unsigned char *xs_deflate(const unsigned char *d, size_t n, size_t *out_len);
unsigned char *xs_inflate(const unsigned char *d, size_t n, size_t *out_len);
uint32_t       xs_crc32(const unsigned char *d, size_t n);

#endif
