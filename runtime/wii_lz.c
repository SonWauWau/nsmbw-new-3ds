/* wii_lz.c - see wii_lz.h. */
#include "wii_lz.h"

uint32_t wii_lz11_size(const uint8_t* in, size_t n, size_t* header_len)
{
    uint32_t size;
    if (n < 4 || in[0] != 0x11) return 0;
    size = (uint32_t)in[1] | (uint32_t)in[2] << 8 | (uint32_t)in[3] << 16;
    if (header_len) *header_len = 4;
    if (size == 0) {
        if (n < 8) return 0;
        size = (uint32_t)in[4] | (uint32_t)in[5] << 8 | (uint32_t)in[6] << 16 | (uint32_t)in[7] << 24;
        if (header_len) *header_len = 8;
    }
    return size;
}

const char* wii_lz11_decode(const uint8_t* in, size_t n, uint8_t* out, uint32_t out_size)
{
    size_t hl = 0, i;
    uint32_t o = 0;
    if (wii_lz11_size(in, n, &hl) != out_size || out_size == 0) return "not a type 0x11 stream of that size";
    i = hl;
    while (o < out_size) {
        unsigned flags, bit;
        if (i >= n) return "input ends before the output is complete";
        flags = in[i++];
        for (bit = 0; bit < 8 && o < out_size; bit++, flags <<= 1) {
            if (!(flags & 0x80)) {
                if (i >= n) return "input ends inside a literal";
                out[o++] = in[i++];
            } else {
                uint32_t len, dist, k;
                unsigned b0;
                if (i >= n) return "input ends inside a reference";
                b0 = in[i];
                if (b0 >> 4 == 0) {
                    if (i + 3 > n) return "input ends inside a reference";
                    len = (((b0 & 0xFu) << 4) | (in[i + 1] >> 4)) + 0x11;
                    dist = (((in[i + 1] & 0xFu) << 8) | in[i + 2]) + 1;
                    i += 3;
                } else if (b0 >> 4 == 1) {
                    if (i + 4 > n) return "input ends inside a reference";
                    len = (((b0 & 0xFu) << 12) | ((uint32_t)in[i + 1] << 4) | (in[i + 2] >> 4)) + 0x111;
                    dist = (((in[i + 2] & 0xFu) << 8) | in[i + 3]) + 1;
                    i += 4;
                } else {
                    if (i + 2 > n) return "input ends inside a reference";
                    len = (b0 >> 4) + 1;
                    dist = (((b0 & 0xFu) << 8) | in[i + 1]) + 1;
                    i += 2;
                }
                if (dist > o) return "reference before the start of the output";
                if (len > out_size - o) return "reference runs past the declared size";
                for (k = 0; k < len; k++, o++) out[o] = out[o - dist];   /* byte by byte: overlaps repeat */
            }
        }
    }
    if (n - i > 3) return "more than 3 bytes of input left after the output is complete";
    return 0;
}
