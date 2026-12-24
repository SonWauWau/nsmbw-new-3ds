/* test_wii_gx_steps.c - the safety checks of wii_gx.c's caches cost every frame a little, none a lot (2026-12-23, "fix micro stutters"): a level's
 * textures and lists come in one frame and used to be read again completely in one frame as well, every 267 frames. Here: 16 textures of 32 KB and
 * the 16 lists of test_wii_gx_cache.c. The most a single frame looks at is measured; a change nobody reported must still be found, wherever it is;
 * a texture that changes while its check is half done must not stay old, nor be drawn with what it never held.
 * gcc -std=gnu11 -I. wii_gx.c test_wii_gx_steps.c -lm */
#define main cache_main
#include "test_wii_gx_cache.c"
#undef main
#define BIG 16
#define BIG_AT(t) (A_TEX + 0x8000u * (unsigned)(t))
static unsigned long wrong, looked;
static void big_xf(void* u, const WiiPicaState* s, const WiiGxXf* x, const uint8_t* d, unsigned nv, const uint16_t* idx, unsigned ni)
{
    (void)u; (void)x; (void)d; (void)nv; (void)idx; (void)ni;
    static uint8_t lin[128 * 128 * 4], now[128 * 128 * 4]; uint8_t avg[4];
    const WiiGxTex* t = s->ntex == 1 ? s->tex[0].tex : NULL;
    if (!t || !t->data || t->w != 128) { CHECK(0, "no texture"); return; }
    wii_gx_decode_texture(ram + BIG_AT(cur_tex), 4, 128, 128, NULL, lin);
    const unsigned pf = wii_gx_pick_format(lin, 128 * 128, avg);
    wii_gx_tile(lin, 128, 128, now, 128, 128, pf);
    looked++; wrong += pf != t->fmt || memcmp(now, t->data, wii_gx_pica_bytes(pf, 128, 128)) != 0;
}
static void big_frame(void)
{
    cp(0xA0, A_POS); cp(0xA4, A_TC);
    for (int t = 0; t < BIG; t++) {
        bp(0x88, 127 | 127 << 10 | 4 << 20); bp(0x94, BIG_AT(t) >> 5); bp(0x80, 0);
        w8(0x40); w32(0x80000000u + A_DL); w32((dl_len(0) + 31) & ~31u); cur_tex = t; send();
    }
    bp(0x49, 0); bp(0x4A, 639 | 455 << 10); bp(0x52, 1 << 14 | 1 << 11); send();
}
static void big_setup(int reports)
{
    static WiiGxBackend be; memset(&be, 0, sizeof be);
    be.draw = be_draw; be.copy = be_copy; be.tex_alloc = be_talloc; be.tex_free = be_tfree; be.xf_alloc = be_alloc; be.xf_draw = big_xf; be.vc_pool = be_pool;
    other_be = &be; setup(1, 3 << 20); wii_gx_ram_reported = reports;
    for (int t = 0; t < BIG; t++) { for (unsigned i = 0; i < 0x8000; i++) ram[BIG_AT(t) + i] = (uint8_t)rnd(); touch(BIG_AT(t), 0x8000); }
    wrong = 0;
}
int main(void)
{
    for (int reports = 1; reports >= 0; reports--) {
        big_setup(reports);
        const WiiGxStats* s = wii_gx_stats();
        big_frame();
        CHECK(s->tex_decoded == BIG, "%llu textures decoded", (unsigned long long)s->tex_decoded);
        uint64_t most = 0, all = 0; const int n = 1200;
        for (int f = 0; f < n; f++) { const uint64_t h = s->tex_hashed_bytes; big_frame(); const uint64_t d = s->tex_hashed_bytes - h; all += d; if (d > most) most = d; }
        printf("  %s: at most %.0f KB of %d KB looked at in one frame, %.1f times each in %d frames\n", reports ? "changes reported" : "no reports", (double)most / 1024, BIG * 32, (double)all / (BIG * 32768.0), n);
        CHECK(most <= (reports ? 16384 : 32768), "one frame looked at %llu bytes", (unsigned long long)most);
        CHECK(all >= BIG * 32768ull * (reports ? 3 : 15), "only %llu bytes looked at in %d frames", (unsigned long long)all, n);
        CHECK(!wrong && s->tex_decoded == BIG && !s->tex_stale, "%lu wrong textures, %llu decoded, %llu stale without any change", wrong, (unsigned long long)s->tex_decoded, (unsigned long long)s->tex_stale);
        int latest = 0; const int limit = reports ? 256 + 32 + 32 : 32 + 16 + 16;      /* due + all of them once + one that had just begun */
        for (int k = 0; k < 40; k++) {                          /* one byte nobody reports, at any moment, also in the middle of a check */
            const int t = (int)(rnd() % BIG); const unsigned at = k == 0 ? 0 : k == 1 ? 0x7FFF : rnd() % 0x8000;
            for (unsigned w = rnd() % 60; w; w--) big_frame();
            const uint64_t dec = s->tex_decoded; ram[BIG_AT(t) + at] ^= 0x5A; wrong = 0;
            int f = 0; do { wrong = 0; big_frame(); f++; } while (wrong && f < 1000);
            CHECK(!wrong && f <= limit, "%s: a changed byte at 0x%X found after %d frames", reports ? "reports" : "no reports", at, f);
            CHECK(s->tex_decoded == dec + 1, "%llu textures made again for one change", (unsigned long long)(s->tex_decoded - dec));
            if (f > latest) latest = f;
        }
        CHECK(!reports || s->tex_stale == 40, "%llu of 40 unreported changes counted", (unsigned long long)s->tex_stale);
        printf("  an unreported byte found after at most %d frames\n", latest);
        if (reports) for (int k = 0; k < 900; k++) {              /* reported ones: never drawn old, half-done checks or not */
            const int t = (int)(rnd() % BIG); for (int i = 0; i < 9; i++) ram[BIG_AT(t) + rnd() % 0x8000] ^= 1; touch(BIG_AT(t), 0x8000);
            for (unsigned w = 1 + rnd() % 12, first = 1; w; w--, first = 0) {
                const uint64_t h = s->tex_hashed_bytes; big_frame(); CHECK(!wrong, "a reported change drawn old");
                CHECK(s->tex_hashed_bytes - h <= (first ? 32768 + 16384 : 16384), "%llu bytes looked at %s", (unsigned long long)(s->tex_hashed_bytes - h), first ? "at a change" : "in a quiet frame");      /* a half-done check must not go on with new texels */
            }
        }
        wii_gx_shutdown();
    }
    /* the lists: one compared a frame, all of them in turn */
    other_be = NULL; setup(1, 3 << 20);
    const WiiGxStats* s = wii_gx_stats();
    uint64_t most = 0; for (int f = 0; f < 60; f++) frame(0);
    const uint64_t c0 = s->vc_checks;
    for (int f = 0; f < 1200; f++) { const uint64_t c = s->vc_checks; frame(0); if (s->vc_checks - c > most) most = s->vc_checks - c; }
    printf("  lists compared: %llu in 1200 frames, at most %llu in one\n", (unsigned long long)(s->vc_checks - c0), (unsigned long long)most);
    CHECK(most == 1 && s->vc_checks - c0 >= LISTS * 3 && !s->vc_stale, "%llu lists compared in one frame, %llu in all", (unsigned long long)most, (unsigned long long)(s->vc_checks - c0));
    wii_gx_shutdown();
    printf("checks in steps: %d checks, %d failed, %lu textures looked at\n", checks, fails, looked);
    return fails != 0;
}
