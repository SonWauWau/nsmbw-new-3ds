/* gx_scissor.h - the GX scissor (EFB pixels, x1 / y1 not included) as the PICA's registers 0x65 - 0x67 for an EFB drawn into
 * pw x ph pixels, row 0 at the top (the PICA counts from the bottom). Outward to whole pixels: an EFB pixel drawn on the Wii is
 * never left out. Up to CIA 39 no scissor was set: the picture's polygons ran into the rows below it, where the game draws its
 * light maps. Pure, host test: test_gx_direct.c. */
#ifndef GX_SCISSOR_H
#define GX_SCISSOR_H
#include <stdint.h>
/* l t r b as C3D_SetScissor takes them (r, b not included); 0: nothing is inside */
static inline int gx_scissor_box(int x0, int y0, int x1, int y1, int pw, int ph, int flip, uint32_t box[4])
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > 640) x1 = 640;
    if (y1 > 528) y1 = 528;
    if (x0 >= x1 || y0 >= y1) { box[0] = box[1] = 0; box[2] = box[3] = 1; return 0; }
    const int l = x0 * pw / 640, r = (x1 * pw + 639) / 640, up = y0 * ph / 528, down = (y1 * ph + 527) / 528;
    box[0] = (uint32_t)l; box[2] = (uint32_t)r;
    box[1] = (uint32_t)(flip ? up : ph - down); box[3] = (uint32_t)(flip ? down : ph - up);
    return 1;
}
/* WiiPicaState cull as the PICA's register 0x40 (= GPU_CULLMODE): 0 all triangles, 1 only those wound clockwise, 2 only the others, seen with
 * y upwards: the way the Wii's picture is seen unless the EFB is drawn upside down. (WII_PICA_CULL_ALL never comes here: nothing is drawn.) */
static inline uint32_t gx_cull_reg(unsigned cull, int flip) { return cull != 1 && cull != 2 ? 0u : (cull == 1) != (flip != 0) ? 2u : 1u; }
static inline void gx_scissor_regs(const uint32_t box[4], uint32_t v[3])
{
    v[0] = 3;                             /* pixels outside are dropped */
    v[1] = box[1] << 16 | box[0];
    v[2] = (box[3] - 1u) << 16 | (box[2] - 1u);
}
#endif
