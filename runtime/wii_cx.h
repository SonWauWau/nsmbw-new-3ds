/* wii_cx.h - header of the data the SDK's CX library unpacks (CXUncompressLZ & co.): a type byte, then the size of the result, little-endian, 24 bits;
 * 0 there: the next word holds it, little-endian. The same as CXGetUncompressedSize (guest 801D8150). test_wii_cx.c */
#ifndef WII_CX_H
#define WII_CX_H
#include <stdint.h>
/* w0, w1: the first two words, read as the guest reads them (big-endian) */
static inline uint32_t wii_cx_size(uint32_t w0, uint32_t w1) { const uint32_t n = __builtin_bswap32(w0) >> 8; return n ? n : __builtin_bswap32(w1); }
#endif
