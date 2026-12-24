/* wii_collide.h - the game's collision check of every actor with every other (8008C9E0), native (2026-12-23). C++, guest memory through PPC_LOAD_*.
 * Almost all pairs end at one of the first tests of 8008C6E0 (same owner, layer, category masks) or, both being rectangles, at the test
 * whether they overlap (8008CBA0 -> 8008CA50); none of these write anything. They are done here, with the owner's values loaded once; a pair
 * that gets further goes to the original, which does everything again. A callback of a hit may change both actors and the list: the outer
 * one's values are loaded again after each call, the next pointer only after it, as the original does.
 * Same single-precision operations in the same order as the original; "not less" is true for a NaN as in its bge. */
#ifndef WII_COLLIDE_H
#define WII_COLLIDE_H
#include <stdint.h>
#include <math.h>
#define WII_COLLIDE_TABLE 0x80310DB0u    /* [type of b * 4 + type of a]: the shape test */
#define WII_COLLIDE_RECTS 0x8008CBA0u    /* two rectangles */

struct WiiCollider {
    uint32_t at, owner, friend_, cat, mask, atk, atk_mask;
    uint8_t off, layers, amiid, shape;
    float x, y, w, h; bool placed;
};
static inline float wii_collide_f32(uint8_t* base, uint32_t a) { (void)base; union { uint32_t u; float f; } v; v.u = PPC_LOAD_U32(a); return v.f; }
static inline void wii_collide_load(uint8_t* base, WiiCollider& c, uint32_t a)
{
    (void)base;
    c.at = a; c.owner = PPC_LOAD_U32(a + 4); c.friend_ = PPC_LOAD_U32(a + 8);
    c.cat = 1u << (PPC_LOAD_U8(a + 44) & 31); if (PPC_LOAD_U8(a + 44) & 32) c.cat = 0;       /* slw: 32..63 give 0 */
    c.atk = 1u << (PPC_LOAD_U8(a + 45) & 31); if (PPC_LOAD_U8(a + 45) & 32) c.atk = 0;
    c.mask = PPC_LOAD_U32(a + 48); c.atk_mask = PPC_LOAD_U32(a + 52);
    c.shape = PPC_LOAD_U8(a + 158); c.layers = PPC_LOAD_U8(a + 159); c.amiid = PPC_LOAD_U8(a + 160); c.off = PPC_LOAD_U8(a + 161) & 2;
    c.placed = false;
}
static inline void wii_collide_place(uint8_t* base, WiiCollider& c)
{
    c.x = wii_collide_f32(base, c.at + 28) + wii_collide_f32(base, c.owner + 172);
    c.y = wii_collide_f32(base, c.at + 32) + wii_collide_f32(base, c.owner + 176);
    c.w = wii_collide_f32(base, c.at + 36); c.h = wii_collide_f32(base, c.at + 40);
    c.placed = true;
}
/* 0: 8008C6E0 would do nothing with the two */
static inline int wii_collide_may(uint8_t* base, WiiCollider& a, uint32_t b)
{
    if (a.at == b) return 0;
    const uint32_t owner = PPC_LOAD_U32(b + 4);
    if (owner == a.owner || owner == a.friend_ || a.owner == PPC_LOAD_U32(b + 8)) return 0;
    if (a.off || (PPC_LOAD_U8(b + 161) & 2)) return 0;
    if (!(a.layers & PPC_LOAD_U8(b + 159)) || a.amiid != PPC_LOAD_U8(b + 160)) return 0;
    WiiCollider o;
    wii_collide_load(base, o, b);
    if (!(a.mask & o.cat) || !(o.mask & a.cat)) return 0;
    if ((a.mask & o.cat & 2) && !(o.atk & a.atk_mask)) return 0;
    if ((o.mask & a.cat & 2) && !(a.atk & o.atk_mask)) return 0;
    if (a.shape || o.shape || PPC_LOAD_U32(WII_COLLIDE_TABLE) != WII_COLLIDE_RECTS) return 1;
    if (!a.placed) wii_collide_place(base, a);
    wii_collide_place(base, o);
    if (!(fabsf(a.x - o.x) < a.w + o.w)) return 0;
    return fabsf(a.y - o.y) < a.h + o.h;
}
/* 8008C9E0: `first` = the head of the list (r13-22560), next at +16; pair(a, b) = 8008C6E0(a, b, 1) */
template <class F> static inline void wii_collide_all(uint8_t* base, uint32_t first, F pair)
{
    for (uint32_t a = first; a; a = PPC_LOAD_U32(a + 16)) {
        WiiCollider c;
        wii_collide_load(base, c, a);
        for (uint32_t b = PPC_LOAD_U32(a + 16); b; b = PPC_LOAD_U32(b + 16))
            if (wii_collide_may(base, c, b)) { pair(a, b); wii_collide_load(base, c, a); }
    }
}
#endif
