/* deflate.h - zlib streams (used inside TIFF files), checksums. */
#ifndef DEFLATE_H
#define DEFLATE_H
#include "base.h"
size_t inflate_to(const u8 *in, size_t n, u8 *out, size_t cap, bool zlib_header);   /* returns the bytes written; fails on damage */
u8 *zlib_compress(const u8 *in, size_t n, size_t *out_n);
void md5_hex(const void *data, size_t n, char out[33]);
#endif
