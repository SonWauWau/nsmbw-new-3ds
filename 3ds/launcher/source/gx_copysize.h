/* gx_copysize.h - size of the VRAM texture behind an EFB -> texture copy on the 3DS (gx_citro.c; the same rule in the
 * VRAM model of tools/gx_replay.c --vram; test_gx_copysize.c).
 *
 * 2026-12-20, CIA 31 in Azahar: 1-1 was plain grey, only Mario and the HUD on it. The level draws two full-screen
 * copies (640x456) a frame; as GX sizes them (power of two, RGBA8) each is 1024x512 = 2 MB, and the world map's one
 * is still held: 6388 KB in all (gx_replay --null on a dump of that frame), with 3.6 MB of VRAM free next to the
 * EFB, its depth and the top target, in two banks no allocation can span. The copies failed ("copy failed" in the
 * log) and sampled as white (no storage), and the game's full-screen composite painted that over the level.
 * The screen shows the picture at 320x228 and the EFB target holds 640 pixels in 512, so a copy of more than
 * 512x256 texels only costs memory. Texcoords are normalised: halving a side changes nothing else. */
#ifndef GX_COPYSIZE_H
#define GX_COPYSIZE_H

#define GX_COPY_MAX_W 512u
#define GX_COPY_MAX_H 256u

/* w, h: the copy texture as wii_gx.c sizes it (powers of two, or a row of 640: wii_gx_efb_row). on 0: that size (CIA 31 and before,
 * --gx-copy-full; a row of 640 needs 1024) */
static inline void gx_copy_dims(unsigned w, unsigned h, int on, unsigned* rw, unsigned* rh)
{
    if (w & (w - 1)) w = on ? GX_COPY_MAX_W : 1024u;       /* the picture fills the whole row, whatever its number of texels */
    while (on && w > GX_COPY_MAX_W) w >>= 1;
    while (on && h > GX_COPY_MAX_H) h >>= 1;
    *rw = w; *rh = h;
}
#endif
