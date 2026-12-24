/*
 * wii_lz.h - Nintendo LZ77 "type 0x11" decoder, the format of NSMBW's .rel.LZ modules (files/rels).
 *
 * Header: byte 0x11, then the decompressed size as 24-bit little endian (0 = a 32-bit LE size follows).
 * Body: a flag byte, MSB first, for the next 8 tokens: 0 = one literal byte, 1 = a back reference:
 *   b0 >> 4 == 0: length ((b0 & 0xF) << 4 | b1 >> 4) + 0x11,             distance ((b1 & 0xF) << 8 | b2) + 1
 *   b0 >> 4 == 1: length ((b0 & 0xF) << 12 | b1 << 4 | b2 >> 4) + 0x111, distance ((b2 & 0xF) << 8 | b3) + 1
 *   otherwise:    length (b0 >> 4) + 1,                                  distance ((b0 & 0xF) << 8 | b1) + 1
 * Written from memory of the public format descriptions (GBATEK / DSDecmp), not from the game's decoder.
 * What makes it trustworthy here: rel_lz_check compares the result with the bytes the GAME's own
 * decoder produced in guest memory (see HANDOFF.md, REL step).
 */
#ifndef WII_LZ_H
#define WII_LZ_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Decompressed size from the header, or 0 if this is not a type 0x11 stream. *header_len gets 4 or 8. */
uint32_t wii_lz11_size(const uint8_t* in, size_t n, size_t* header_len);

/* Decodes the whole stream into out (out_size must equal wii_lz11_size). Returns NULL on success or the
 * reason: truncated input, a reference before the start of the output, output overrun. Trailing input
 * after the last token is allowed only as padding (at most 3 bytes plus the unused flag bits). */
const char* wii_lz11_decode(const uint8_t* in, size_t n, uint8_t* out, uint32_t out_size);

#ifdef __cplusplus
}
#endif
#endif
