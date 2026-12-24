/*
 * gx_replay - runs a --gx-dump stream through wii_gx.c (the 3DS GX front-end) and the software PICA model
 * (wii_gx_soft.c), writes the frame ending at EFB->XFB copy K as a binary PPM. Same inputs and frame numbering
 * as gx_render.py, so both pictures of the same copy can be compared.
 *   gx_replay gx_dump.bin ram.bin out.ppm [--copy K] [--tev-check]   (K < 0 counts from the end; default -1)
 * --tev-check: for every distinct TEV setup drawn in that frame, runs the PICA combiner program wii_gx_tev_map made
 * (wii_gx_soft_combine) and the GX formula of gx_render.py (tools/gx_tev_ref.h) on 2000 random inputs and lists
 * the setups whose results differ by more than 2/255, marked EXACT? when the map claimed to be exact.
 * --frames DIR: draws every frame and writes DIR/frame_NNNNN.ppm, printing "frame N approx [...]" per frame (tests).
 * A RAM file shorter than MEM1 map + MEM2 is zero-padded.
 * --efb-dir DIR: writes every EFB -> texture copy of that frame as DIR/efbcopy_NNN_ADDR.pam (RGBA, gx_render.py's
 * --efb-all numbering).
 * --vram small|full: the 3DS VRAM model (one frame mode): EFB copies get storage as gx_citro.c gives it (two banks,
 * copy textures of at most 512x256 = small, or of GX size = full); a copy without storage samples as on the 3DS
 * (small: transparent black, full: white as up to CIA 31), a halved one has half the texels. Prints "vram model:".
 * --xf SHBIN: wii_gx.c's GPU transform path (backend xf_draw) through the real 3DS vertex shader (gx_xf.v.pica built
 * with picasso) run by the host PICA model wii_pica_vsh.c; its vertices go on to the backend's draw. Works in every
 * mode. --xf-check: every such vertex against the CPU path's vertex of the same run (summary line "xf check:").
 * --xf-null: that path offered but nothing drawn (wii_gx.c's own CPU work on it, with --null and --prof-instr).
 * --f24 1|2 (with --xf): the shader with the 16 mantissa bits of the real PICA (1 rounds, 2 cuts; Azahar has 23), the depth
 * reversed as gx_citro.c does it (gx_zrange.h); --f24-fwd: not reversed (CIA 38). --no-fold: every run through the shader's
 * general path instead of a short one (wii_xf_fold.h) where it can; --no-cull: runs whose box is off screen are drawn too;
 * --boxes: a box for every run (else only for those of the vertex cache, which a single frame does not fill).
 * --gpu-trace FILE (with --xf): the frame of --copy K as the GPU gets it (states, transformed vertices, indices, texels,
 * EFB copies, vertex shader instructions per draw) for tools/gpu_cost.c. Host-only binary, private game data.
 * Build: tools/build_gx_replay.sh. Game data: the dumps and pictures are private.
 */
#include "wii_gxthread.h"
#include "../wii_gx.h"
#include "../wii_gx_soft.h"
#include "../wii_pica_vsh.h"
#include "../wii_xf_chunk.h"
#include "../wii_xf_fold.h"
#include "../wii_xf_layout.h"
#include "gpu_trace.h"
#include <math.h>
#include "gx_tev_ref.h"
#include "../3ds/launcher/source/gx_copysize.h"
#include "../3ds/launcher/source/gx_zrange.h"
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* --prof: wii_gx's sampled time split (wii_gx.h) with the host clock, printed at the end.
 * --prof-instr: the same in user-mode instructions retired (Linux perf counter): Azahar charges a fixed time per
 * ARM instruction, so this is the closer host proxy for the 3DS emulator than time. */
static int g_prof; static uint64_t g_prof_at5;
static uint64_t host_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
#ifdef __linux__
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <unistd.h>
static int g_instr_fd = -1;
static uint64_t host_instr(void) { uint64_t n = 0; if (read(g_instr_fd, &n, sizeof n) != (ssize_t)sizeof n) n = 0; return n; }
static int instr_open(void)
{
    struct perf_event_attr a; memset(&a, 0, sizeof a);
    a.type = PERF_TYPE_HARDWARE; a.size = sizeof a; a.config = PERF_COUNT_HW_INSTRUCTIONS; a.exclude_kernel = 1; a.exclude_hv = 1;
    g_instr_fd = (int)syscall(__NR_perf_event_open, &a, 0, -1, -1, 0);
    return g_instr_fd >= 0;
}
#else
static uint64_t host_instr(void) { return 0; }
static int instr_open(void) { return 0; }
#endif
static void replay(const uint8_t* d, size_t dn);
static void replay_timed(const uint8_t* d, size_t dn)
{
    if (!g_prof) { replay(d, dn); return; }
    uint64_t (*clk)(void) = host_ns;
    if (g_prof == 2) {
        if (instr_open()) clk = host_instr;
        else { printf("--prof-instr: no instruction counter here, timing instead\n"); g_prof = 1; }
    }
    wii_gx_clock = clk;
    const uint64_t t0 = clk();
    replay(d, dn);
    const double tot = (double)(clk() - t0);
    if (g_prof == 2 && g_prof_at5 && wii_gx_stats()->frames > 5)       /* without the first frames' textures and vertices */
        printf("from the 6th frame on: %.3f M instructions per frame\n", (double)(clk() - g_prof_at5) / 1e6 / (double)(wii_gx_stats()->frames - 5));
    double est[WII_GX_PROF_N], sum = 0;
    wii_gx_prof_estimate(wii_gx_stats(), NULL, est);
    const WiiGxStats* st = wii_gx_stats();
    if (g_prof == 2)
        printf("GX instruction split (--prof-instr, %llu of %llu draws counted): replay %.1f M instructions (%.2f M per frame, "
               "%.0f per vertex) =", (unsigned long long)st->prof_sampled, (unsigned long long)st->prof_draws, tot / 1e6,
               st->frames ? tot / 1e6 / (double)st->frames : 0.0, st->verts ? tot / (double)st->verts : 0.0);
    else
        printf("GX time split (--prof, %llu of %llu draws timed): replay %.2f s =", (unsigned long long)st->prof_sampled,
               (unsigned long long)st->prof_draws, tot / 1e9);
    for (int i = 0; i < WII_GX_PROF_N; i++) { printf(" %s %.1f%%", wii_gx_prof_names[i], 100.0 * est[i] / tot); sum += est[i]; }
    printf(", rest (stream, registers, dump reading) %.1f%%\n", 100.0 * (tot - sum) / tot);
}

#define MEM1_MAP 0x01E00000u
#define MEM2_PHYS 0x10000000u
#define MEM2_SIZE (64u << 20)

static uint8_t* g_ram;

static const uint8_t* ram(uint32_t addr, uint32_t n)
{
    const uint32_t p = addr & 0x3FFFFFFF;
    if ((uint64_t)p + n <= MEM1_MAP) return g_ram + p;
    if (p >= MEM2_PHYS && (uint64_t)p + n <= (uint64_t)MEM2_PHYS + MEM2_SIZE) return g_ram + MEM1_MAP + (p - MEM2_PHYS);
    if (p >= MEM1_MAP && (uint64_t)p + n <= MEM1_MAP + 0x03400000u) return g_ram + p;      /* recorded with WII_FLAT_RAM: MEM2 follows MEM1 */
    return NULL;
}

static uint8_t* ram_host(uint32_t addr) { return (uint8_t*)ram(addr, 1); }

static const char* g_frames_dir;
static WiiGxStats g_prev_stats;
static unsigned long long g_xf_lay_bad, g_xf_nonfinite, g_xf_padded;   /* padded: runs with an array whose stride is wider than its own components */
static unsigned long long g_xf_tex_runs;
/*    hardware rules: wii_xf_layout_hw_bad draws; uniforms / fixed attributes not finite */
static unsigned long long g_xf_relaid;           /* draws copied into L3 because L0 breaks the rules */
static int g_xf_layout = 0;                       /* --xf-layout N (wii_xf_layout.h; 0 = what the 3DS uses first), -1: inputs as wii_gx.c gives them */
static int g_xf_check;                           /* --xf-check (below); per frame: vertices it could not compare */
static unsigned long long g_xc_skip, g_xc_skip_frame, g_xc_ill, g_xc_ill_frame;
static struct { unsigned frame; uint32_t addr; uint8_t val; } g_pokes[16];   /* --poke F:ADDR:VAL: after frame F */
static int g_npokes;
static void on_frame(void* user, const uint8_t* rgb, int w, int h, uint32_t index)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/frame_%05u.ppm", g_frames_dir, index);
    FILE* f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    fwrite(rgb, 1, (size_t)w * h * 3, f);
    fclose(f);
    const WiiGxStats* e = wii_gx_stats();
    printf("frame %u approx", index);
    for (int i = 0; i < WII_GX_APPROX_COUNT; i++)
        if (e->approx[i] != g_prev_stats.approx[i]) printf(" [%d %s x%llu]", i, wii_gx_approx_names[i], (unsigned long long)(e->approx[i] - g_prev_stats.approx[i]));
    printf("\n");
    if (g_xf_check) printf("frame %u xf out of range %llu ill-conditioned %llu\n", index, g_xc_skip - g_xc_skip_frame, g_xc_ill - g_xc_ill_frame);
    g_xc_skip_frame = g_xc_skip; g_xc_ill_frame = g_xc_ill;
    g_prev_stats = *e;
    for (int i = 0; i < g_npokes; i++) if (g_pokes[i].frame == index) { uint8_t* p = ram_host(g_pokes[i].addr); if (p) *p = g_pokes[i].val; }
    (void)user;
}

static uint8_t* slurp(const char* path, size_t* len)
{
    FILE* f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); *len = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t* b = malloc(*len ? *len : 1);
    if (fread(b, 1, *len, f) != *len) { perror(path); exit(1); }
    fclose(f);
    return b;
}

static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* ---- --tev-check */
static int g_check, g_check_on;
static struct { uint64_t key; double maxd; int exact; unsigned draws; uint32_t bp[256], kregs[8]; unsigned ntexgen;
                WiiPicaState st; } g_seen[4096];
static int g_nseen;

static uint64_t tev_key(const uint32_t* bp, const uint32_t* kregs, unsigned ntexgen)
{
    uint64_t h = 1469598103934665603ull ^ ntexgen;
    static const uint8_t regs[] = {0x00, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F};
    for (unsigned i = 0; i < sizeof regs; i++) h = (h ^ bp[regs[i]]) * 1099511628211ull;
    for (unsigned r = 0xC0; r < 0xE8; r++) h = (h ^ bp[r]) * 1099511628211ull;
    for (unsigned r = 0xF6; r < 0xFE; r++) h = (h ^ bp[r]) * 1099511628211ull;
    for (int i = 0; i < 8; i++) h = (h ^ kregs[i]) * 1099511628211ull;
    return h;
}

static uint32_t g_rng = 12345;
static double rnd8(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    const unsigned v = (g_rng >> 16) & 0x3FF;
    return v < 64 ? 0.0 : v < 128 ? 1.0 : (double)(v & 255) / 255.0;
}

static int g_trace, g_trace_on; static unsigned g_trace_n;
static int g_owner_x = -1, g_owner_y = -1; static int32_t g_watch;
static WiiGxSoft* g_soft;
static void on_draw(const uint32_t bp[256], const uint32_t kregs[8], unsigned ntexgen, const WiiPicaState* st,
                    const WiiGxTevMap* map, unsigned prim, unsigned count, const WiiPicaVtx* tv, unsigned ntv)
{
    if (g_soft->owner) g_soft->cur_draw = (int32_t)g_trace_n + 1;
    if (g_trace_on) {                            /* same line format as the gx_render.py trace (scratch copy) */
        printf("draw %u prim %02X n %u", g_trace_n++, prim, count);
        if (ntv) {
            const WiiPicaVtx* v = &tv[0];
            const float iw = 1.0f / v->pos[3];
            printf(" v0 %.1f %.1f %.4f col %u %u %u %u", g_soft->rect_x + (v->pos[0] * iw + 1) * 0.5f * g_soft->w,
                   g_soft->rect_y + (1 - v->pos[1] * iw) * 0.5f * g_soft->h, -v->pos[2] * iw, v->col[0], v->col[1], v->col[2], v->col[3]);
            printf(" tc");
            for (unsigned k = 0; k < 3 && k < ntv; k++) {
                const WiiGxTex* t = st->ntex ? st->tex[0].tex : NULL;
                const float fx = t ? (float)t->iw / t->w : 1, fy = t ? (float)t->ih / t->h : 1;
                if (st->ntex) printf(" %.3f,%.3f", tv[k].tc[0][0] / fx, tv[k].tc[0][1] / fy); else printf(" -");
            }
            printf(" TG");
            for (int u = 0; u < map->ntex; u++) {
                const WiiGxTex* t = st->tex[u].tex;
                const float fx = t ? (float)t->iw / t->w : 1, fy = t ? (float)t->ih / t->h : 1;
                printf(" %u:%.3f,%.3f", map->unit_map_texcoord[u], tv[0].tc[u][0] / fx, tv[0].tc[u][1] / fy);
            }
        }
        if (getenv("GX_TRACE_TEX") && st->ntex) {
            for (int u = 0; u < map->ntex; u++) {
                const unsigned mi = map->unit_map_texmap[u];
                if (mi >= 8) { printf(" [u%d baked stage %u coord %u tex %ux%u]", u, mi - 8, map->unit_map_texcoord[u], st->tex[u].tex ? st->tex[u].tex->w : 0, st->tex[u].tex ? st->tex[u].tex->h : 0); continue; }
                const uint32_t im0 = mi < 4 ? bp[0x88 + mi] : bp[0xA8 + mi - 4], im3 = mi < 4 ? bp[0x94 + mi] : bp[0xB4 + mi - 4];
                const uint32_t m0 = mi < 4 ? bp[0x80 + mi] : bp[0xA0 + mi - 4];
                printf(" [u%d map %u fmt %u %ux%u @%08X mode0 %06X wrap %u %u tex %ux%u]", u, mi, (im0 >> 20) & 15, (im0 & 0x3FF) + 1,
                       ((im0 >> 10) & 0x3FF) + 1, (im3 & 0xFFFFFF) << 5, m0, st->tex[u].wrap_s, st->tex[u].wrap_t,
                       st->tex[u].tex ? st->tex[u].tex->w : 0, st->tex[u].tex ? st->tex[u].tex->h : 0);
            }
            if ((bp[0] >> 16) & 7) {
                const unsigned ns = ((bp[0] >> 10) & 15) + 1;
                printf(" IND nind %u iref %06X ss %06X %06X mtx", (bp[0] >> 16) & 7, bp[0x27], bp[0x25], bp[0x26]);
                for (int i = 0; i < 9; i++) printf(" %06X", bp[0x06 + i]);
                for (unsigned q = 0; q < ns; q++) {
                    const uint32_t order = bp[0x28 + q / 2] >> (12 * (q & 1));
                    printf(" | s%u cmd %06X c %06X a %06X map %u coord %u en %u", q, bp[0x10 + q], bp[0xC0 + 2 * q], bp[0xC1 + 2 * q], order & 7, (order >> 3) & 7, (order >> 6) & 1);
                }
                for (unsigned i = 0; i < (bp[0x103F & 0] & 0) + 8 && i < ntexgen; i++) {}
            }
            printf(" sc %d,%d,%d,%d", st->sc_x0, st->sc_y0, st->sc_x1, st->sc_y1);
            printf(" nst %d blend %u %u %u %u ztest %u write %u%u", st->nstages, st->blend_on, st->blend_eq, st->blend_src, st->blend_dst, st->ztest_on, st->write_rgb, st->write_a);
        }
        printf("\n");
        if (getenv("GX_TRACE_PICA")) {
            for (int q = 0; q < st->nstages; q++) {
                const WiiPicaStage* z = &st->st[q];
                printf("   pica %d: rgb f%u s%u src %02X %02X %02X op %X %X %X | a f%u s%u src %02X %02X %02X op %X %X %X | k %02X%02X%02X%02X\n", q,
                       z->func_rgb, z->scale_rgb, z->src_rgb[0], z->src_rgb[1], z->src_rgb[2], z->op_rgb[0], z->op_rgb[1], z->op_rgb[2],
                       z->func_a, z->scale_a, z->src_a[0], z->src_a[1], z->src_a[2], z->op_a[0], z->op_a[1], z->op_a[2],
                       z->konst[0], z->konst[1], z->konst[2], z->konst[3]);
            }
            printf("   buf upd rgb %X a %X\n", st->buf_upd_rgb, st->buf_upd_a);
        }
    }
    if (!g_check_on) return;
    const uint64_t key = tev_key(bp, kregs, ntexgen);
    for (int i = 0; i < g_nseen; i++) if (g_seen[i].key == key) { g_seen[i].draws++; return; }
    if (g_nseen == 4096) return;
    double maxd = 0;
    for (int t = 0; t < 2000; t++) {
        double tex[8][8][4], ras[2][4];
        for (int a = 0; a < 8; a++) for (int b = 0; b < 8; b++) for (int k = 0; k < 4; k++) tex[a][b][k] = rnd8();
        for (int c = 0; c < 2; c++) for (int k = 0; k < 4; k++) ras[c][k] = rnd8();
        double ref[4];
        gx_tev_ref(bp, kregs, ntexgen, tex, ras, ref);
        float prim[4], tx[WII_PICA_TEXUNITS][4], out[4];
        for (int k = 0; k < 4; k++) prim[k] = (float)ras[map->ras_chan][k];
        for (int u = 0; u < WII_PICA_TEXUNITS; u++) {
            unsigned tm = u < map->ntex ? map->unit_map_texmap[u] : 0, tc = u < map->ntex ? map->unit_map_texcoord[u] : 0;
            if (tm >= 8) {                       /* baked indirect stage: reads the stage's own texel */
                const unsigned s = tm - 8, order = bp[0x28 + s / 2] >> (12 * (s & 1));
                tm = order & 7; tc = (order >> 3) & 7;
            }
            for (int k = 0; k < 4; k++) tx[u][k] = u < map->ntex ? (float)tex[tm][tc][k] : 0.0f;
        }
        wii_gx_soft_combine(st, prim, tx, out);
        for (int k = 0; k < 4; k++) { const double d = fabs(out[k] - ref[k]); if (d > maxd) maxd = d; }
    }
    g_seen[g_nseen].key = key; g_seen[g_nseen].maxd = maxd; g_seen[g_nseen].exact = map->exact; g_seen[g_nseen].draws = 1;
    memcpy(g_seen[g_nseen].bp, bp, sizeof g_seen[0].bp); memcpy(g_seen[g_nseen].kregs, kregs, sizeof g_seen[0].kregs);
    g_seen[g_nseen].ntexgen = ntexgen; g_seen[g_nseen].st = *st;
    g_nseen++;
}

static void tev_report(void)
{
    int bad = 0, bad_exact = 0;
    for (int i = 0; i < g_nseen; i++) {
        if (g_seen[i].maxd <= 2.0 / 255) continue;
        bad++; bad_exact += g_seen[i].exact;
        const uint32_t* bp = g_seen[i].bp;
        const unsigned ns = ((bp[0] >> 10) & 15) + 1;
        printf("TEV %s max diff %.3f, %u draws, %u GX stages, ntexgen %u, nind %u -> %d PICA stages\n",
               g_seen[i].exact ? "EXACT?" : "approx", g_seen[i].maxd, g_seen[i].draws, ns, g_seen[i].ntexgen,
               (bp[0] >> 16) & 7, g_seen[i].st.nstages);
        printf("   regs");
        for (int r = 0; r < 8; r++) printf(" %06X", bp[0xE0 + r]);
        printf(" konst");
        for (int r = 0; r < 8; r++) printf(" %06X", g_seen[i].kregs[r]);
        printf("\n   texmaps");
        for (int t = 0; t < 4; t++)
            printf(" [%d fmt %u %ux%u @%08X]", t, (bp[0x88 + t] >> 20) & 15, (bp[0x88 + t] & 0x3FF) + 1, ((bp[0x88 + t] >> 10) & 0x3FF) + 1, (bp[0x94 + t] & 0xFFFFFF) << 5);
        printf("\n");
        for (unsigned s = 0; s < ns; s++) {
            const uint32_t order = bp[0x28 + s / 2] >> (12 * (s & 1)), ksel = bp[0xF6 + s / 2] >> (10 * (s & 1));
            printf("   stage %u: cenv %06X aenv %06X order map %u coord %u en %u chan %u kc %u ka %u\n", s,
                   bp[0xC0 + 2 * s], bp[0xC1 + 2 * s], order & 7, (order >> 3) & 7, (order >> 6) & 1, (order >> 7) & 7,
                   (ksel >> 4) & 31, (ksel >> 9) & 31);
        }
        for (int p = 0; p < g_seen[i].st.nstages; p++) {
            const WiiPicaStage* q = &g_seen[i].st.st[p];
            printf("   pica %d: rgb f%u s%u src %02X %02X %02X op %X %X %X | a f%u s%u src %02X %02X %02X op %X %X %X | k %02X%02X%02X%02X\n", p,
                   q->func_rgb, q->scale_rgb, q->src_rgb[0], q->src_rgb[1], q->src_rgb[2], q->op_rgb[0], q->op_rgb[1], q->op_rgb[2],
                   q->func_a, q->scale_a, q->src_a[0], q->src_a[1], q->src_a[2], q->op_a[0], q->op_a[1], q->op_a[2],
                   q->konst[0], q->konst[1], q->konst[2], q->konst[3]);
        }
    }
    printf("tev-check: %d distinct TEV setups in the frame, %d differ (%d of them claimed exact)\n", g_nseen, bad, bad_exact);
}

static const char* g_efb_dir;
static unsigned g_efb_n;
static void (*g_soft_copy)(void*, const WiiGxCopy*, int);
/* --vram: libctru's vramAlloc = two 3 MB banks, first fit, no block across them (fragmentation not modelled). Bank A
 * holds the EFB colour (512x264) and the top target (240x800), bank B the EFB depth (gx_efbwin.h; CIA 45). */
static int g_vram = -1;                           /* 1 small, 0 full */
static long long g_vfree[2] = { 3072 * 1024 - 512 * 264 * 4 - 240 * 800 * 4, 3072 * 1024 - 512 * 264 * 4 };
static struct { const void* handle; unsigned w, h; int bank; } g_vt[1024];
static unsigned g_nvt;
static unsigned long long g_v_ok, g_v_lost, g_v_frame_lost;
static void vram_free(const void* h)
{
    for (unsigned i = 0; i < g_nvt; i++) if (g_vt[i].handle == h) {
        if (g_vt[i].bank >= 0) g_vfree[g_vt[i].bank] += 4ll * g_vt[i].w * g_vt[i].h;
        g_vt[i] = g_vt[--g_nvt];
        return;
    }
}
static void (*g_vram_inner_free)(void*, void*);
static void vram_tex_free(void* u, void* h) { vram_free(h); g_vram_inner_free(u, h); }
static void vram_copy(const WiiGxCopy* c, int in_frame)
{
    WiiGxTex* t = c->tex;
    unsigned i = 0, rw, rh;
    while (i < g_nvt && g_vt[i].handle != t->handle) i++;
    if (i == g_nvt) { if (g_nvt == 1024) return; g_nvt++; g_vt[i].handle = t->handle; g_vt[i].bank = -1; }
    gx_copy_dims(t->w, t->h, g_vram, &rw, &rh);
    if (g_vt[i].bank < 0) {
        const long long n = 4ll * rw * rh;
        g_vt[i].w = rw; g_vt[i].h = rh;
        for (int b = 0; b < 2 && g_vt[i].bank < 0; b++) if (g_vfree[b] >= n) { g_vfree[b] -= n; g_vt[i].bank = b; }
    }
    if (g_vt[i].bank >= 0) g_v_ok++; else { g_v_lost++; g_v_frame_lost += in_frame; }
    if (!in_frame || !t->data) return;
    if (g_vt[i].bank < 0) { memset(t->data, g_vram ? 0 : 255, (size_t)t->w * t->h * 4); return; }
    const unsigned fx = t->w / rw, fy = t->h / rh;   /* halved: every fx x fy block its average */
    if (fx == 1 && fy == 1) return;
    for (unsigned y = 0; y < t->ih; y += fy) for (unsigned x = 0; x < t->iw; x += fx) {
        unsigned sum[4] = {0}, n = 0;
        for (unsigned j = 0; j < fy; j++) for (unsigned k = 0; k < fx; k++) if (y + j < t->ih && x + k < t->iw) {
            const uint8_t* p = t->data + wii_gx_tiled_offset(x + k, y + j, t->w, t->h);
            for (int q = 0; q < 4; q++) sum[q] += p[q];
            n++;
        }
        for (unsigned j = 0; j < fy; j++) for (unsigned k = 0; k < fx; k++) if (y + j < t->ih && x + k < t->iw) {
            uint8_t* p = t->data + wii_gx_tiled_offset(x + k, y + j, t->w, t->h);
            for (int q = 0; q < 4; q++) p[q] = (uint8_t)((sum[q] + n / 2) / n);
        }
    }
}
static void dump_copy(void* u, const WiiGxCopy* c, int drawn)
{
    WiiGxSoft* s = (WiiGxSoft*)u;
    const int in_frame = (int64_t)s->copies == s->target;
    g_soft_copy(u, c, drawn);
    if (g_vram >= 0 && !c->to_xfb && c->tex && c->tex->handle) vram_copy(c, in_frame);
    if (!g_efb_dir || !in_frame || c->to_xfb || !c->tex || !c->tex->data) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/efbcopy_%03u_%08X.pam", g_efb_dir, g_efb_n++, c->dest);
    FILE* f = fopen(path, "wb");
    if (!f) { perror(path); return; }
    fprintf(f, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", c->tex->iw, c->tex->ih);
    for (unsigned y = 0; y < c->tex->ih; y++)
        for (unsigned x = 0; x < c->tex->iw; x++) {
            uint8_t px[4];
            wii_gx_texel(c->tex, x, y, px);
            fwrite(px, 1, 4, f);
        }
    fclose(f);
}

/* --leave-out SEED (with --frames): the backend refuses frames at random, as gx_citro.c does when the GPU is busy; after one the whole EFB is
 * cleared to that frame's clear values. The frames that are drawn must look as they do without it (test_gx_skip.sh). */
static uint32_t g_leave; static unsigned g_nleft, g_nmust, g_nanew;
static struct { uint8_t rgba[4]; uint32_t z; int left; } g_lv = {{0, 0, 0, 255}, 0xFFFFFF, 0};     /* as wii_gx_soft_init */
static void (*g_lv_copy)(void*, const WiiGxCopy*, int);
static void* (*g_lv_alloc)(void*, unsigned, unsigned, unsigned, uint8_t**);
static void* lv_alloc(void* u, unsigned w, unsigned h, unsigned fmt, uint8_t** data) { return g_lv_alloc(u, w == 640 ? 1024 : w, h, fmt, data); }     /* efb_rows_same: room for both */
static int lv_begin(void* u)
{
    WiiGxSoft* s = (WiiGxSoft*)u;
    g_leave = g_leave * 1103515245u + 12345u;
    if (wii_gx_must_draw) g_nmust++;
    else if (g_leave >> 16 & 1) { g_nleft++; g_lv.left = 1; return 0; }
    if ((g_leave >> 20 & 1) == 0 && !g_lv.left) { g_nanew++; g_lv.left = wii_gx_efb_anew = 1; wii_gx_efb_row ^= 1024u ^ 640u; }     /* the same after a drawn one: gx_res.h */
    if (g_lv.left)
        for (size_t i = 0; i < (size_t)WII_GX_SOFT_EFB_W * WII_GX_SOFT_EFB_H; i++) { for (int k = 0; k < 4; k++) s->rgba[4 * i + (size_t)k] = g_lv.rgba[k] / 255.0f; s->z[i] = g_lv.z; }
    g_lv.left = 0;
    return 1;
}
static void lv_copy(void* u, const WiiGxCopy* c, int drawn)
{
    WiiGxSoft* s = (WiiGxSoft*)u;
    if (c->to_xfb) { if (c->clear_rgb || c->clear_a) memcpy(g_lv.rgba, c->clear_rgba, 4); if (c->clear_z) g_lv.z = c->clear_zval; }
    if (drawn) { g_lv_copy(u, c, drawn); return; }
    if (c->to_xfb) { s->copies++; s->w = c->w; s->h = c->h; s->rect_x = c->x; s->rect_y = c->y; }
}
static WiiGxStats g_at_begin;
static int g_have_begin;
static int g_warm;                               /* --warm N: so many frames before it are drawn too (what is kept from one frame to the next is there) */
static int check_frame_begin(void* u)
{
    WiiGxSoft* s = (WiiGxSoft*)u;
    if ((int64_t)s->copies == s->target) { g_at_begin = *wii_gx_stats(); g_have_begin = 1; }
    g_check_on = g_check && (int64_t)s->copies == s->target;
    g_trace_on = g_trace && (int64_t)s->copies == s->target;
    s->watch = g_trace_on ? g_watch : 0;
    return (int64_t)s->copies <= s->target && (int64_t)s->copies >= s->target - g_warm;
}

/* --thread: the stream goes through wii_gxthread (the launcher's GX thread mode: ring, consumer thread, publish
 * and sync) in 32-byte bursts, with a sync or a publish at random frame ends (seeded); wii_gx runs on that thread.
 * The pictures must be identical to the plain replay (same bytes, in order, cut elsewhere). */
static int g_gt_done;
static int g_thread;
static unsigned long long g_thread_syncs;
static void thread_consume(const uint8_t* d, size_t n) { wii_gx_run(d, n); }
static void replay(const uint8_t* d, size_t n)
{
    size_t o = 12;
    unsigned r = 12345;
    if (g_thread && wii_gxthread_start(g_thread == 2 ? 4096 : (size_t)1 << 20, thread_consume, 2)) { fprintf(stderr, "--thread: cannot start\n"); exit(1); }
    while (o + 16 <= n) {
        const uint32_t t = be32(d + o), len = be32(d + o + 12);
        if (o + 16 + len > n) { fprintf(stderr, "note: last record cut by the stop, dropped\n"); break; }
        if (t == 1 && g_thread) {
            if (len % 32) { fprintf(stderr, "--thread: stream record of %u bytes (not whole bursts)\n", len); exit(1); }
            for (uint32_t i = 0; i < len; i += 32) wii_gxthread_put32(d + o + 16 + i);
            r = r * 1103515245u + 12345u;
            if ((r >> 16) % 3 == 0) { wii_gxthread_sync(); g_thread_syncs++; } else wii_gxthread_publish();
        } else if (t == 1) wii_gx_run(d + o + 16, len);
        o += 16 + len;
        if (g_gt_done) break;                       /* --gpu-trace: the frame is written */
    }
    if (g_thread) {
        wii_gxthread_stop();
        const WiiGxThreadStats* ts = wii_gxthread_stats();
        printf("thread: %llu bytes through a %s ring, %llu pieces, %llu syncs, %llu ring-full waits\n", (unsigned long long)ts->bytes,
               g_thread == 2 ? "4 KB" : "1 MB", (unsigned long long)ts->pieces, g_thread_syncs, (unsigned long long)ts->full_waits);
    }
}

static double g_null_mb = -1;
static int null_begin(void* u) { (void)u; return 1; }
static unsigned long long g_null_runs, g_null_draws;   /* runs of consecutive draws with an identical state */
/* what one frame hands the backend: vertices and indices (gx_citro.c's VBO / index buffer need), and the peaks */
static unsigned long long g_fr_nv, g_fr_ni, g_peak_nv, g_peak_ni, g_bad_idx;
static unsigned g_peak_nv_frame, g_peak_ni_frame;
/* --tri-hash (null mode): a hash of every triangle the backend gets (its 3 vertices' bytes, in order) and the same
 * hash of the triangles each GX draw should give (wii_gx_debug_draw: prim and vertices, expanded here as gx_render.py
 * does). Equal: the index lists are right; equal with --no-runs / --slow-vtx: runs and the vertex paths change no
 * triangle. Vertex bytes only (WiiPicaState holds pointers). */
static int g_tri_hash;
static uint64_t g_tri_got = 1469598103934665603ull, g_tri_want = 1469598103934665603ull;
static unsigned long long g_tri_got_n, g_tri_want_n;
static uint64_t tri_mix(uint64_t h, const WiiPicaVtx* a, const WiiPicaVtx* b, const WiiPicaVtx* c)
{
    const WiiPicaVtx* t[3] = {a, b, c};
    for (int k = 0; k < 3; k++) {
        const uint8_t* p = (const uint8_t*)t[k];
        for (size_t i = 0; i < sizeof *a; i++) h = (h ^ p[i]) * 1099511628211ull;
    }
    return h;
}
static void tri_expect(const uint32_t bp[256], const uint32_t kregs[8], unsigned ntexgen, const WiiPicaState* st,
                       const WiiGxTevMap* map, unsigned prim, unsigned count, const WiiPicaVtx* tv, unsigned ntv)
{
    (void)bp; (void)kregs; (void)ntexgen; (void)st; (void)map; (void)ntv;
    #define T_(a, b, c) (g_tri_want = tri_mix(g_tri_want, &tv[a], &tv[b], &tv[c]), g_tri_want_n++)
    if (prim == 0x80 || prim == 0x88) { for (unsigned i = 0; i + 3 < count; i += 4) { T_(i, i + 1, i + 2); T_(i, i + 2, i + 3); } }
    else if (prim == 0x90) { for (unsigned i = 0; i + 2 < count; i += 3) T_(i, i + 1, i + 2); }
    else if (prim == 0x98) { for (unsigned i = 0; i + 2 < count; i++) T_(i, i + 1 + (i & 1), i + 2 - (i & 1)); }     /* all wound as the first */
    else if (prim == 0xA0) { for (unsigned i = 1; i + 1 < count; i++) T_(0, i, i + 1); }
    #undef T_
}
static void null_draw(void* u, const WiiPicaState* st, const WiiPicaVtx* v, unsigned nv, const uint16_t* idx, unsigned ni)
{
    static WiiPicaState prev; static int have;
    (void)u; (void)v;
    if (!have || memcmp(&prev, st, sizeof prev)) { g_null_runs++; prev = *st; have = 1; }
    g_null_draws++;
    g_fr_nv += nv; g_fr_ni += ni;
    for (unsigned i = 0; i < ni; i++) g_bad_idx += idx[i] >= nv;
    if (g_tri_hash)
        for (unsigned i = 0; i + 2 < ni; i += 3)
            if (idx[i] < nv && idx[i + 1] < nv && idx[i + 2] < nv) { g_tri_got = tri_mix(g_tri_got, &v[idx[i]], &v[idx[i + 1]], &v[idx[i + 2]]); g_tri_got_n++; }
}
/* --poke FRAME:ADDR:BYTE (repeatable): writes guest RAM after EFB->XFB copy FRAME (null mode; tests texture change
   detection). Prints "frame N decoded D" after every frame. */
static int g_per_frame, g_report_tex;
static unsigned g_null_frames;
/* VRAM of the EFB copy targets as gx_citro.c holds them (hardware run 6: entering 1-1 went to 0.1 vi/s on the 2DS;
   VRAM free 3.6 MB after the EFB + top targets): every texture an EFB copy went to becomes a VRAM render target of
   its (power of two) size, RGBA8, kept while the texture lives. Tracked per WiiGxTex (pointer + size). */
static struct { const WiiGxTex* t; unsigned w, h; unsigned last; } g_ct[512];
static unsigned g_nct, g_ct_frame_n;
static unsigned long long g_ct_peak, g_ct_cur;
static unsigned g_ct_peak_frame, g_ct_peak_n;
static void ct_note(const WiiGxCopy* c)
{
    if (!c->tex) return;
    unsigned i = 0;
    while (i < g_nct && g_ct[i].t != c->tex) i++;
    if (i == g_nct) { if (g_nct == 512) return; g_nct++; g_ct[i].t = c->tex; g_ct[i].w = g_ct[i].h = 0; }
    if (g_ct[i].w != c->tex->w || g_ct[i].h != c->tex->h) {
        g_ct_cur -= 4ull * g_ct[i].w * g_ct[i].h;
        g_ct[i].w = c->tex->w; g_ct[i].h = c->tex->h;
        g_ct_cur += 4ull * g_ct[i].w * g_ct[i].h;
    }
    g_ct[i].last = g_null_frames;
    g_ct_frame_n++;
}
static void null_copy(void* u, const WiiGxCopy* c, int drawn)
{
    (void)u; (void)drawn;
    if (!c->to_xfb) { ct_note(c); return; }
    if (g_prof == 2 && g_null_frames == 4) g_prof_at5 = wii_gx_clock();
    if (g_null_frames == 4 && getenv("RIP_OUT")) raise(SIGUSR2);         /* tools/gx_hot.py: samples from here on */
    if (getenv("XF_INDUMP") && g_null_frames < 3)
        fprintf(stderr, "xfb copy frame %u: clear rgb %d a %d z %d rgba %u %u %u %u\n", g_null_frames, c->clear_rgb, c->clear_a, c->clear_z,
                c->clear_rgba[0], c->clear_rgba[1], c->clear_rgba[2], c->clear_rgba[3]);
    if (g_ct_cur > g_ct_peak) { g_ct_peak = g_ct_cur; g_ct_peak_frame = g_null_frames; g_ct_peak_n = g_nct; }
    if (g_per_frame) {
        unsigned live = 0; unsigned long long used = 0;
        for (unsigned i = 0; i < g_nct; i++) if (g_ct[i].last == g_null_frames) { live++; used += 4ull * g_ct[i].w * g_ct[i].h; }
        printf("frame %u copy targets: %u copies, %u targets used this frame (%llu KB), %u known (%llu KB VRAM held)\n",
               g_null_frames, g_ct_frame_n, live, used / 1024, g_nct, g_ct_cur / 1024);
    }
    g_ct_frame_n = 0;
    if (g_npokes || g_report_tex) printf("frame %u decoded %llu failed %llu\n", g_null_frames, (unsigned long long)wii_gx_stats()->tex_decoded,
                                          (unsigned long long)wii_gx_stats()->tex_alloc_failed);
    if (g_per_frame) {                   /* --per-frame: draws / vertices / EFB copies of each frame */
        static WiiGxStats prev;
        const WiiGxStats* st = wii_gx_stats();
        printf("frame %u draws %llu verts %llu copies %llu backend verts %llu idx %llu\n", g_null_frames, (unsigned long long)(st->draws - prev.draws),
               (unsigned long long)(st->verts - prev.verts), (unsigned long long)(st->efb_copies - prev.efb_copies), g_fr_nv, g_fr_ni);
        prev = *st;
    }
    if (g_fr_nv > g_peak_nv) { g_peak_nv = g_fr_nv; g_peak_nv_frame = g_null_frames; }
    if (g_fr_ni > g_peak_ni) { g_peak_ni = g_fr_ni; g_peak_ni_frame = g_null_frames; }
    g_fr_nv = g_fr_ni = 0;
    for (int i = 0; i < g_npokes; i++) if (g_pokes[i].frame == g_null_frames) { uint8_t* p = ram_host(g_pokes[i].addr); if (p) *p = g_pokes[i].val; }
    g_null_frames++;
}
static int g_fail_alloc, g_fail_alloc_arg;   /* --fail-alloc N: the first N allocations after wii_gx_init fail (null mode) */
static void* null_tex_alloc(void* u, unsigned w, unsigned h, unsigned fmt, uint8_t** data)
{
    (void)u;
    if (g_fail_alloc > 0) { g_fail_alloc--; *data = NULL; return NULL; }
    *data = malloc(wii_gx_pica_bytes(fmt, w, h)); return *data;
}
static void null_tex_free(void* u, void* h) { (void)u; free(h); }

/* --linear MB [--budget MB] (with --frames): the 3DS linear heap as gx_citro.c uses it. Allocations fail when the
   bytes held + the bytes freed but not yet given back exceed MB; frees come back two frame begins later (gx_citro.c
   defers them: the GPU may still read them). */
static long long g_lin_cap = -1, g_lin_held, g_lin_pend[3];
static double g_budget_mb = 64;
static unsigned long long g_lin_failed;
static void* (*g_inner_alloc)(void*, unsigned, unsigned, unsigned, uint8_t**);
static void (*g_inner_free)(void*, void*);
static int (*g_inner_begin)(void*);
typedef struct { void* inner; size_t n; int vram; } LinTex;
static void (*g_inner_copy)(void*, const WiiGxCopy*, int);
static void* lin_alloc(void* u, unsigned w, unsigned h, unsigned fmt, uint8_t** data)
{
    const size_t n = wii_gx_pica_bytes(fmt, w, h);
    if (g_lin_held + g_lin_pend[0] + g_lin_pend[1] + (long long)n > g_lin_cap) { g_lin_failed++; *data = NULL; return NULL; }
    LinTex* t = malloc(sizeof *t);
    t->inner = g_inner_alloc(u, w, h, fmt, data); t->n = n; t->vram = 0;
    g_lin_held += (long long)n;
    return t;
}
static void lin_free(void* u, void* h)
{
    LinTex* t = (LinTex*)h;
    if (!t) return;
    g_inner_free(u, t->inner);
    if (!t->vram) { g_lin_held -= (long long)t->n; g_lin_pend[1] += (long long)t->n; }   /* given back after the next two begins */
    free(t);
}
/* gx_citro.c: the first EFB copy into a texture turns it into a VRAM render target; its linear storage is freed
   (deferred like any free). The soft backend still gets the copy (its data pointer is untouched here). */
static void lin_copy(void* u, const WiiGxCopy* c, int drawn)
{
    if (!c->to_xfb && drawn && c->tex && c->tex->handle) {
        LinTex* t = (LinTex*)c->tex->handle;
        if (!t->vram) { t->vram = 1; g_lin_held -= (long long)t->n; g_lin_pend[1] += (long long)t->n; }
    }
    if (g_inner_copy) g_inner_copy(u, c, drawn);
}
static int lin_begin(void* u)
{
    g_lin_pend[0] = g_lin_pend[1]; g_lin_pend[1] = 0;   /* simplification: one begin moves "now" to "later", the next frees */
    return g_inner_begin(u);
}

/* ---- --xf: the GPU transform through the host model of the 3DS shader */
static PicaShbin g_xf_sh;
static int g_zmode = GX_Z_IN | GX_Z_REV;         /* --f24: how the depth is turned (gx_zrange.h; the 3DS's way), --f24-fwd: 0 */
static int g_chunks = 1;                         /* only the parts of a run that can be seen (wii_xf_chunk.h) */
static unsigned long long g_chunk_runs, g_chunk_pieces, g_chunk_left, g_gpu_verts, g_gpu_tris;
static int g_fold = 1, g_cull = 1;               /* the shader's short path / runs that are off screen left out, as gx_citro.c */
static int g_folded;                             /* the run just drawn went through the short path */
static unsigned long long g_kind_runs[4], g_kind_verts[4], g_kind_instr[4], g_cull_runs, g_cull_verts, g_cull_bad, g_box_bad;
static unsigned long long g_why_runs[WII_XF_WHY_N], g_why_verts[WII_XF_WHY_N];
static float g_efb[4][4] = {{1, 0, 0, 0}, {0, 456.0f / 528, 0, 1 - 456.0f / 528}, {0, 0, 1, 0}, {0, 0, 0, 1}};   /* neutral clip space -> the EFB's */
static void efb_rect(int x, int y, int w, int h)   /* gx_citro.c efb_matrix */
{
    g_efb[0][0] = (float)w / 640; g_efb[0][3] = (2.0f * x + w) / 640 - 1;
    g_efb[1][1] = (float)h / 528; g_efb[1][3] = 1 - (2.0f * y + h) / 528;
}
static const WiiGxXf* g_gt_x;                    /* --gpu-trace: the xf draw being handed on */
static WiiGxXfLoc g_xf_loc;
static PicaVshUniforms g_xf_u;
static int g_xf_on;
static const char* g_xf_path;
static WiiPicaVtx* g_xf_out; static size_t g_xf_ocap; static unsigned g_xf_nout;
static void (*g_xf_inner)(void*, const WiiPicaState*, const WiiPicaVtx*, unsigned, const uint16_t*, unsigned);
static unsigned long long g_xf_runs, g_xf_verts, g_xf_instr, g_xf_errs;
static int xf_get(void* u, const char* name, int* count)
{
    int idx = -1, n = 0;
    (void)u;
    if (!pica_shbin_uniform(&g_xf_sh, name, &idx, &n)) return -1;
    *count = n;
    return idx;
}
/* A ring far larger than a frame: what one call returned stays as it is until the frame ends (wii_gx.h: runs may be held back) */
#define XFR_RING (48u << 20)
static uint8_t* xfr_alloc(void* u, unsigned bytes, unsigned nidx, uint16_t** idx)
{
    static uint8_t* ring; static size_t at;
    const size_t db = ((size_t)bytes + 15) & ~(size_t)15, need = db + (((size_t)nidx * 2 + 15) & ~(size_t)15);
    (void)u;
    if (!ring) ring = aligned_alloc(16, XFR_RING);
    if (!ring || need > XFR_RING) { fprintf(stderr, "xf: out of memory\n"); exit(1); }
    if (at + need > XFR_RING) at = 0;
    uint8_t* const p = ring + at;
    at += need;
    *idx = (uint16_t*)(void*)(p + db);
    return p;
}
static void xfr_draw(void* u, const WiiPicaState* st, const WiiGxXf* x, const uint8_t* data, unsigned nv,
                     const uint16_t* idx, unsigned ni)
{
    /* what gx_direct.c does: the matrix rows written since they were sent last go out with the next run that reads them, as they are then;
       the other uniforms (proj = identity: the soft backend takes neutral
       clip space), then per vertex the attribute loader and the shader */
    static uint32_t pend[3]; static float rows[WII_GX_XF_ROWS][4];
    for (int i = 0; i < 3; i++) pend[i] |= x->rows_dirty[i];
    static float proj[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    const int zm = pica_vsh_f24 ? g_zmode : 0;   /* turned as on the 3DS, turned back below (the soft backend takes neutral depth) */
    proj[2][2] = gx_z_scale(zm); proj[2][3] = gx_z_off(zm);
    wii_gx_xf_uniforms(x, &g_xf_loc, (const float (*)[4])proj, g_xf_u.f, &g_xf_u.b);
    float clip[4][4]; WiiXfFold fold;
    memcpy(clip, g_xf_u.f[g_xf_loc.proj], sizeof clip);
    g_folded = g_fold && g_xf_loc.b_fast >= 0 && g_xf_layout == 0 ? wii_xf_fold(x, (const float (*)[4])clip, &fold) : WII_XF_GENERAL;
    if (!g_folded || g_folded == WII_XF_SKIN) {
        for (int r = 0; r < WII_GX_XF_ROWS; r++) if (pend[r >> 5] >> (r & 31) & 1) memcpy(rows[r], x->xfm + 4 * r, 16);
        memset(pend, 0, sizeof pend);
    }
    memcpy(g_xf_u.f[g_xf_loc.xfm], rows, sizeof rows);
    int cull = 0;
    WiiXfPiece pc[WII_XF_PIECES] = {{0, ni}};
    unsigned np = 1;
    if (g_fold && !g_folded) { g_why_runs[wii_xf_fold_why]++; g_why_verts[wii_xf_fold_why] += nv;
        if (getenv("XF_WHY") && g_xf_runs < (unsigned long long)atoi(getenv("XF_WHY"))) fprintf(stderr, "xf: run %llu, %u vertices: short path refused, reason %d\n", g_xf_runs, nv, wii_xf_fold_why); }
    if (g_folded) {                              /* the short path reads nothing else: the rest is made useless */
        for (int r = g_folded == WII_XF_SKIN ? g_xf_loc.proj : g_xf_loc.xfm; r < g_xf_loc.uk[2] + 1; r++) for (int k = 0; k < 4; k++) g_xf_u.f[r][k] = 1e6f;
        memcpy(g_xf_u.f[g_xf_loc.proj], fold.c, fold.n * sizeof fold.c[0]);
        g_xf_u.b = wii_xf_fold_bools(&fold, &g_xf_loc, g_xf_u.b);
        float ec[4][4]; WiiXfFold cc;
        for (int r = 0; r < 4; r++) for (int k = 0; k < 4; k++) { double v = 0; for (int j = 0; j < 4; j++) v += (double)g_efb[r][j] * x->view_clip[j][k]; ec[r][k] = (float)v; }
        if (x->has_box && g_folded != WII_XF_SKIN) {
            wii_xf_fold(x, (const float (*)[4])ec, &cc);
            cull = wii_xf_box_outside((const float (*)[4])cc.c, x->box);
            if (x->nchunk && g_chunks && g_cull) {
                float win[4];
                wii_xf_window(st, 0, win);
                np = wii_xf_chunks_visible(x->chunk, ni, x->box, (const float (*)[4])cc.c, win, st->cull, pc);
                g_chunk_runs++;
            }
        }
    }
    if (getenv("XF_ZDUMP") && g_xf_runs < 3) {
        const float* q = g_xf_u.f[g_xf_loc.proj + 2]; const float* m = x->xfm;
        fprintf(stderr, "xf z: run %llu proj row2 %a %a %a %a | xfm row2 %a %a %a %a | pscale %a %a %a %a | in0 fmt %u cnt %u\n", g_xf_runs,
                q[0], q[1], q[2], q[3], m[8], m[9], m[10], m[11], x->pscale[0], x->pscale[1], x->pscale[2], x->pscale[3],
                x->in[0].fmt, x->in[0].cnt);
    }
    if (getenv("XF_INDUMP") && g_xf_runs < (unsigned long long)atoi(getenv("XF_INDUMP"))) {   /* input layout per xf run */
        fprintf(stderr, "xf in: run %llu nv %u ni %u b", g_xf_runs, nv, ni);
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
            const WiiGxXfInput* a = &x->in[i];
            if (a->cnt) fprintf(stderr, " | v%d fmt %u cnt %u stride %u off %u", i, a->fmt, a->cnt, a->stride, a->off);
            else fprintf(stderr, " | v%d fixed %g %g %g %g", i, a->fixed[0], a->fixed[1], a->fixed[2], a->fixed[3]);
        }
        fprintf(stderr, " | u_on %u%u%u stq %u%u%u dual %u%u%u norm %u%u%u\n", x->u_on[0], x->u_on[1], x->u_on[2], x->u_stq[0], x->u_stq[1],
                x->u_stq[2], x->u_dual[0], x->u_dual[1], x->u_dual[2], x->u_norm[0], x->u_norm[1], x->u_norm[2]);
    }
    if (nv > g_xf_ocap) { g_xf_ocap = nv * 2; free(g_xf_out); g_xf_out = malloc(g_xf_ocap * sizeof *g_xf_out); }
    /* --xf-layout N: the inputs through wii_xf_layout.c's layout N (what gx_citro.c gives the PICA), loaded by its model */
    static uint8_t* lay_raw; static size_t lay_cap;
    WiiXfLayout lay;
    if (g_xf_layout >= 0) {
        const size_t need = wii_xf_layout_bytes(x, nv, g_xf_layout) + 16;
        if (need > lay_cap) { lay_cap = 2 * need; free(lay_raw); lay_raw = malloc(lay_cap); }
        if (g_folded) wii_xf_layout_fold(x, data, fold.kind, fold.norm, &lay);
        else wii_xf_layout_build(x, data, nv, g_xf_layout, (uint8_t*)(((uintptr_t)lay_raw + 15) & ~(uintptr_t)15), &lay);
        if (!g_xf_layout && lay.bad) {           /* as gx_citro.c */
            const size_t n3 = wii_xf_layout_bytes(x, nv, 3) + 16;
            if (n3 > lay_cap) { lay_cap = 2 * n3; free(lay_raw); lay_raw = malloc(lay_cap); }
            wii_xf_layout_build(x, data, nv, 3, (uint8_t*)(((uintptr_t)lay_raw + 15) & ~(uintptr_t)15), &lay);
            g_xf_relaid++;
        }
        if (wii_xf_layout_hw_bad(&lay) && g_xf_lay_bad++ < 4) fprintf(stderr, "xf: hardware rule: layout %d with a stride that is not its attributes' size (run %llu)\n", g_xf_layout, g_xf_runs);
    }
    {
        int pad = 0;
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) { const WiiGxXfInput* a = &x->in[i]; pad |= a->cnt && (a->size ? a->size : a->stride) != a->cnt * (a->fmt == WII_GX_XF_FLOAT ? 4 : a->fmt == WII_GX_XF_SHORT ? 2 : 1); }
        g_xf_padded += pad; g_xf_tex_runs += x->u_on[0] || x->u_on[1] || x->u_on[2];
    }
    {   /* 3dbrew GPU/Pitfalls: NaN parameters can hang the GPU */
        int bad = 0;
        for (int r = 0; r < 96; r++) for (int c = 0; c < 4; c++) bad |= !isfinite(g_xf_u.f[r][c]);
        for (int i = 0; i < WII_GX_XF_INPUTS; i++) if (!x->in[i].cnt) for (int c = 0; c < 4; c++) bad |= !isfinite(x->in[i].fixed[c]);
        if (bad && g_xf_nonfinite++ < 4) {
            fprintf(stderr, "xf: hardware rule: a uniform or fixed attribute is NaN or infinite (run %llu):", g_xf_runs);
            for (int r = 0; r < 96; r++) for (int c = 0; c < 4; c++) if (!isfinite(g_xf_u.f[r][c])) fprintf(stderr, " c%d%s.%c=%g", r, r >= g_xf_loc.xfm && r < g_xf_loc.xfm + 66 ? " (GX matrix row)" : "", "xyzw"[c], (double)g_xf_u.f[r][c]);
            for (int i = 0; i < WII_GX_XF_INPUTS; i++) if (!x->in[i].cnt) for (int c = 0; c < 4; c++) if (!isfinite(x->in[i].fixed[c])) fprintf(stderr, " v%d.%c", i, "xyzw"[c]);
            fprintf(stderr, "\n");
        }
    }
    static PicaVshUniforms keep;
    if (pica_vsh_f24) { keep = g_xf_u; for (int r = 0; r < 96; r++) for (int k = 0; k < 4; k++) g_xf_u.f[r][k] = pica_f24_round(g_xf_u.f[r][k], pica_vsh_f24); }
    PicaVshStats vs = {0, 0};
    unsigned outcode = 0x3F;
    for (unsigned v = 0; v < nv; v++) {
        float in[16][4], out[16][4];
        memset(in, 0, sizeof in); memset(out, 0, sizeof out);
        if (g_folded) for (int i = 0; i < 16; i++) for (int k = 0; k < 4; k++) in[i][k] = 1e6f;    /* an input the short path must not read */
        if (g_xf_layout >= 0) wii_xf_layout_load(&lay, v, pica_attr_fill, in);
        else for (int i = 0; i < WII_GX_XF_INPUTS; i++) {
            const WiiGxXfInput* a = &x->in[i];
            if (a->cnt) pica_load_attr(data + a->off + (size_t)v * a->stride, a->fmt, a->cnt, in[i]);
            else memcpy(in[i], a->fixed, 16);
        }
        if (pica_vsh_f24) for (int i = 0; i < 16; i++) for (int k = 0; k < 4; k++) in[i][k] = pica_f24_round(in[i][k], pica_vsh_f24);
        char err[160];
        if (pica_vsh_run(&g_xf_sh, &g_xf_u, (const float (*)[4])in, out, &vs, err, sizeof err)) {
            if (g_xf_errs++ < 4) fprintf(stderr, "xf: shader error: %s\n", err);
        }
        WiiPicaVtx* o = &g_xf_out[v];
        float p[4], c[4], t[4];
        pica_vsh_output(&g_xf_sh, (const float (*)[4])out, PICA_OUT_POSITION, p);
        if (pica_vsh_f24 && p[3] != 0.0f) {      /* the rasterizer gets z / w in the same precision */
            const float iw = pica_f24_round(1.0f / p[3], pica_vsh_f24);
            p[2] = (float)(((double)pica_f24_round(p[2] * iw, pica_vsh_f24) - gx_z_off(zm)) / gx_z_scale(zm) * p[3]);
        }
        memcpy(o->pos, p, 16);
        if (x->has_box) {                        /* the box holds every position; a run left out has every vertex outside one side */
            for (int k = 0; k < 3; k++) if (!(in[0][k] >= x->box[k] && in[0][k] <= x->box[3 + k]) && k < x->in[WII_GX_XF_POS].cnt && x->box[k] > -1e30f) { g_box_bad++; break; }
            float e[4]; for (int r = 0; r < 4; r++) e[r] = g_efb[r][0] * p[0] + g_efb[r][1] * p[1] + g_efb[r][2] * p[2] + g_efb[r][3] * p[3];
            outcode &= (unsigned)(e[0] < -e[3]) | (unsigned)(e[0] > e[3]) << 1 | (unsigned)(e[1] < -e[3]) << 2 | (unsigned)(e[1] > e[3]) << 3 | (unsigned)(e[2] < -e[3]) << 4 | (unsigned)(e[2] > 0) << 5;
        }
        pica_vsh_output(&g_xf_sh, (const float (*)[4])out, PICA_OUT_COLOR, c);
        for (int k = 0; k < 4; k++) {            /* Azahar: |c| saturated at the vertex; the rasterizer's u8 rounds */
            float a = fabsf(c[k]); if (a > 1.0f) a = 1.0f;
            o->col[k] = (uint8_t)lrintf(a * 255.0f);
        }
        static const unsigned sem[3] = {PICA_OUT_TEXCOORD0, PICA_OUT_TEXCOORD1, PICA_OUT_TEXCOORD2};
        for (int k = 0; k < 3; k++) { pica_vsh_output(&g_xf_sh, (const float (*)[4])out, sem[k], t); o->tc[k][0] = t[0]; o->tc[k][1] = t[1]; }
    }
    if (pica_vsh_f24) g_xf_u = keep;
    g_xf_nout = nv;
    g_xf_runs++; g_xf_verts += nv; g_xf_instr += vs.instr;
    g_kind_runs[g_folded]++; g_kind_verts[g_folded] += nv; g_kind_instr[g_folded] += vs.instr;
    if (cull) {
        g_cull_runs++; g_cull_verts += nv;
        if (!outcode && g_cull_bad++ < 4) fprintf(stderr, "xf: run %llu left out although a vertex may be on screen\n", g_xf_runs);
        if (g_cull) return;
    }
    g_gt_x = x;
    for (unsigned i = 0; i < np; i++) {
        g_xf_inner(u, st, g_xf_out, nv, idx + pc[i].first, pc[i].n);
        g_gpu_tris += pc[i].n / 3;
        uint32_t cache[32]; unsigned at = 0;     /* the PICA's cache of finished vertices as Citra has it: the last 32, by index */
        memset(cache, 255, sizeof cache);
        for (unsigned k = 0; k < pc[i].n; k++) {
            const uint32_t v = idx[pc[i].first + k]; int hit = 0;
            for (int c = 0; c < 32 && !hit; c++) hit = cache[c] == v;
            if (!hit) { cache[at++ & 31] = v; g_gpu_verts++; }
        }
    }
    unsigned left = ni; for (unsigned i = 0; i < np; i++) left -= pc[i].n;
    g_chunk_left += left / 3; g_chunk_pieces += np;
    g_gt_x = NULL;
}
/* --xf-check: the shader's vertices against the CPU path's (the same run). Values the PICA cannot hold (float24: up
 * to ~1.8e19; non-finite) have no defined result: a CPU-path position or texcoord past 1e18 or not finite is not
 * compared (counted, "out of float24 range"); NaN on both sides is equal. (The CPU path computes projection and
 * viewport in steps and can overflow to inf / NaN where the shader's composed matrix stays finite: random streams
 * with 1e9-scale inputs, never the game dumps.) Ill-conditioned vertices (|w| < 1e-3 of the largest component, or
 * more than 64 screens outside) are compared like the others but counted per frame: there a rounding difference of
 * one ulp moves visible edges of big triangles (random matrices), so pictures of such frames are not compared. */
/* z against the PICA clip volume -w <= z <= 0 (hardware run 5: GPU-transform draws invisible on the 2DS, drawn in
 * Azahar): shader vertices exactly on a z plane (|d| <= 1e-6 |w|, d = z or z + w), and outside it */
static unsigned long long g_xc_zedge0, g_xc_zedgew, g_xc_zout;
static unsigned long long g_xc_n, g_xc_pos_bad, g_xc_col_bad, g_xc_tc_bad, g_xc_runs, g_xc_pos_skip, g_xc_tc_skip;
static double g_xc_pos_max, g_xc_tc_max; static int g_xc_col_max;
static unsigned long long g_xc_soft_n, g_xc_soft_bad; static double g_xc_soft_tc;   /* the short path: colours without the last
    rounding (up to 1 of 255), normalised normals taken as of length 1 (wii_xf_fold.h) */
static void xf_check(const WiiGxXf* x, const uint8_t* data, unsigned nv, const uint16_t* idx, unsigned ni, const WiiPicaVtx* cpu)
{
    (void)data; (void)idx; (void)ni;
    if (g_xf_nout != nv) { fprintf(stderr, "xf check: %u vertices drawn, %u from the CPU path\n", g_xf_nout, nv); g_xc_pos_bad += nv; return; }
    g_xc_runs++;
    for (unsigned v = 0; v < nv; v++) {
        const WiiPicaVtx* a = &g_xf_out[v]; const WiiPicaVtx* b = &cpu[v];
        {
            const double z = a->pos[2], w = fabs((double)a->pos[3]);
            g_xc_zedge0 += fabs(z) <= 1e-6 * w;
            g_xc_zedgew += fabs(z + a->pos[3]) <= 1e-6 * w;
            g_xc_zout += z > 0 || z < -(double)a->pos[3];
            if (getenv("XF_ZDUMP") && g_xc_n < 40) fprintf(stderr, "xf z: vertex %llu z %.9g (%a) w %.9g\n", g_xc_n, z, (double)a->pos[2], (double)a->pos[3]);
        }
        double m = 1e-6, e = 0;
        int prange = 1, tskip = 0;
        for (int k = 0; k < 4; k++) if (!isfinite(b->pos[k]) || fabsf(b->pos[k]) > 1e18f) prange = 0;
        for (int k = 0; k < 4; k++) { if (fabs(b->pos[k]) > m) m = fabs(b->pos[k]); }
        if (prange) for (int k = 0; k < 4; k++) { const double d = fabs((double)a->pos[k] - b->pos[k]) / m; if (d > e || isnan(d)) e = isnan(d) ? 1e30 : d; }
        else g_xc_pos_skip++;
        if (prange) {
            const double w = fabs(b->pos[3]), mx = fmax(fabs(b->pos[0]), fmax(fabs(b->pos[1]), fabs(b->pos[2])));
            g_xc_ill += w < 1e-3 * mx || mx > 64.0 * w;
        }
        if (e > g_xc_pos_max) g_xc_pos_max = e;
        int cbad = 0;
        for (int k = 0; k < 4; k++) { const int d = abs((int)a->col[k] - (int)b->col[k]); if (d > (g_folded != 0)) cbad = 1; if (d > g_xc_col_max) g_xc_col_max = d; }
        g_xc_soft_n += g_folded == WII_XF_FAST;
        double te = 0;
        for (int u = 0; u < 3; u++) for (int k = 0; k < 2; k++) {
            const double r = b->tc[u][k], q = a->tc[u][k];
            if (isnan(r) && isnan(q)) continue;
            if (!isfinite(r) || fabs(r) > 1e18) { tskip = 1; continue; }
            const double d = fabs(q - r) / (fabs(r) > 1.0 ? fabs(r) : 1.0);
            if (g_folded == WII_XF_FAST && x->u_norm[u]) { if (d > g_xc_soft_tc || isnan(d)) g_xc_soft_tc = d; if (!(d < 0.03)) g_xc_soft_bad++; continue; }
            if (d > te || isnan(d)) te = isnan(d) ? 1e30 : d;
        }
        if (te > g_xc_tc_max) g_xc_tc_max = te;
        g_xc_tc_skip += tskip;
        g_xc_skip += !prange || tskip;
        const int pbad = e > 1e-4, tbad = te > 1e-4;
        g_xc_pos_bad += pbad; g_xc_col_bad += cbad; g_xc_tc_bad += tbad;
        if ((pbad || cbad || tbad) && g_xc_pos_bad + g_xc_col_bad + g_xc_tc_bad <= 6) {
            fprintf(stderr, "xf check: run %llu vertex %u: pos %g %g %g %g / cpu %g %g %g %g; col %u %u %u %u / %u %u %u %u; "
                    "tc0 %g %g / %g %g, tc1 %g %g / %g %g, tc2 %g %g / %g %g\n", g_xc_runs, v,
                    a->pos[0], a->pos[1], a->pos[2], a->pos[3], b->pos[0], b->pos[1], b->pos[2], b->pos[3],
                    a->col[0], a->col[1], a->col[2], a->col[3], b->col[0], b->col[1], b->col[2], b->col[3],
                    a->tc[0][0], a->tc[0][1], b->tc[0][0], b->tc[0][1], a->tc[1][0], a->tc[1][1], b->tc[1][0], b->tc[1][1],
                    a->tc[2][0], a->tc[2][1], b->tc[2][0], b->tc[2][1]);
        }
        g_xc_n++;
    }
}
/* --xf-null: the GPU transform path offered, nothing drawn (wii_gx.c's own CPU work on that path: --prof-instr) */
static int g_xf_null;
static void xfr_null_draw(void* u, const WiiPicaState* st, const WiiGxXf* x, const uint8_t* data, unsigned nv,
                          const uint16_t* idx, unsigned ni)
{
    (void)u; (void)st; (void)x; (void)data; (void)idx; (void)ni;
    g_xf_runs++; g_xf_verts += nv;
}
/* --vcache MB: wii_gx.c's vertex cache with a pool of MB; --vc-check: every hit converted again and compared */
static double g_vc_mb = -1;
static uint8_t* vc_pool(void* u, size_t* bytes) { (void)u; *bytes = (size_t)(g_vc_mb * 1048576.0) & ~(size_t)15; return aligned_alloc(16, *bytes); }
static void (*g_xf_copy)(void*, const WiiGxCopy*, int);
static void xfr_copy(void* u, const WiiGxCopy* c, int drawn)
{
    if (g_xf_copy) g_xf_copy(u, c, drawn);
    if (c->to_xfb) efb_rect(c->x, c->y, c->w, c->h);
}
static void xf_wrap(WiiGxBackend* be)
{
    if (g_vc_mb > 0) be->vc_pool = vc_pool;
    if (g_xf_null) { be->xf_alloc = xfr_alloc; be->xf_draw = xfr_null_draw; return; }
    if (!g_xf_on) return;
    g_xf_copy = be->copy; be->copy = xfr_copy;
    g_xf_inner = be->draw;
    be->xf_alloc = xfr_alloc; be->xf_draw = xfr_draw;
    if (g_xf_check) wii_gx_debug_xf = xf_check;
}
static void xf_report(void)
{
    if (g_xf_null) printf("xf null: %llu runs, %llu vertices handed over\n", g_xf_runs, g_xf_verts);
    if (!g_xf_on) return;
    printf("xf shader: %llu runs, %llu vertices, %.1f shader instructions per vertex, %llu shader errors\n", g_xf_runs, g_xf_verts,
           g_xf_verts ? (double)g_xf_instr / g_xf_verts : 0.0, g_xf_errs);
    printf("xf hardware rules (layout %d): %llu shader, %llu stride, %llu not finite\n", g_xf_layout, g_xf_errs, g_xf_lay_bad, g_xf_nonfinite);
    if (g_xf_relaid) printf("xf draws copied together for the PICA: %llu\n", g_xf_relaid);
    printf("xf runs: %llu textured, %llu with a padded array\n", g_xf_tex_runs, g_xf_padded);
    static const char* const kind[4] = {"general", "short", "short with normals", "short with matrices per vertex"};
    static const char* const why[WII_XF_WHY_N] = {"", "matrix rows", "colour product", "source", "normals", "q per vertex"};
    for (int i = 0; i < 4; i++) if (g_kind_runs[i]) printf("xf path %s: %llu runs, %llu vertices (%.1f %%), %.1f instructions a vertex\n", kind[i], g_kind_runs[i], g_kind_verts[i],
        100.0 * g_kind_verts[i] / g_xf_verts, (double)g_kind_instr[i] / g_kind_verts[i]);
    for (int i = 0; i < WII_XF_WHY_N; i++) if (g_why_runs[i]) printf("xf short paths refused, %s: %llu runs %llu vertices\n", why[i], g_why_runs[i], g_why_verts[i]);
    printf("xf off screen by their box: %llu runs, %llu vertices (%.1f %%), %llu wrongly; %llu boxes do not hold their vertices\n", g_cull_runs, g_cull_verts, g_xf_verts ? 100.0 * g_cull_verts / g_xf_verts : 0.0, g_cull_bad, g_box_bad);
    printf("xf parts: %llu runs looked at, %llu triangles left out; to the GPU: %llu pieces, %llu triangles, %llu vertices (cache of 32)\n", g_chunk_runs, g_chunk_left, g_chunk_pieces, g_gpu_tris, g_gpu_verts);
    if (g_xf_check) printf("xf short path check: %llu vertices, texcoords from normals off by at most %.3g, %llu over 0.03\n", g_xc_soft_n, g_xc_soft_tc, g_xc_soft_bad);
    if (g_xf_check)
        printf("xf check: %llu vertices in %llu runs; position max rel error %.3g (%llu over 1e-4), color %llu differ (max %d), "
               "texcoord max rel error %.3g (%llu over 1e-4); out of float24 range, not compared: %llu positions, %llu texcoords\n",
               g_xc_n, g_xc_runs, g_xc_pos_max, g_xc_pos_bad, g_xc_col_bad, g_xc_col_max, g_xc_tc_max, g_xc_tc_bad,
               g_xc_pos_skip, g_xc_tc_skip);
    if (g_xf_check)
        printf("xf z: %llu vertices exactly on z = 0, %llu exactly on z = -w, %llu outside -w <= z <= 0 (float32)\n",
               g_xc_zedge0, g_xc_zedgew, g_xc_zout);
}

/* ---- --gpu-trace (tools/gpu_trace.h) */
static FILE* g_gt;
static const char* g_gt_path;
static struct { const WiiGxTex* t; const uint8_t* data; uint32_t id; } g_gt_tex[4096];
static unsigned g_gt_ntex; static uint32_t g_gt_nextid = 1;
static void (*g_gt_draw)(void*, const WiiPicaState*, const WiiPicaVtx*, unsigned, const uint16_t*, unsigned);
static void (*g_gt_copy)(void*, const WiiGxCopy*, int);
static unsigned long long g_gt_instr0;
static void gt_put(const void* p, size_t n) { if (fwrite(p, 1, n, g_gt) != n) { perror(g_gt_path); exit(1); } }
static uint32_t gt_tex(const WiiGxTex* t)
{
    if (!t || !t->data) return 0;
    for (unsigned i = 0; i < g_gt_ntex; i++) if (g_gt_tex[i].t == t && g_gt_tex[i].data == t->data) return g_gt_tex[i].id;
    if (g_gt_ntex == 4096) return 0;
    GpuTraceTex r = { GPU_TRACE_TEX, g_gt_nextid++, t->w, t->h, t->iw, t->ih, t->fmt, (uint32_t)wii_gx_pica_bytes(t->fmt, t->w, t->h) };
    gt_put(&r, sizeof r); gt_put(t->data, r.bytes);
    g_gt_tex[g_gt_ntex].t = t; g_gt_tex[g_gt_ntex].data = t->data; g_gt_tex[g_gt_ntex++].id = r.id;
    return r.id;
}
static void gt_forget(const WiiGxTex* t) { for (unsigned i = 0; i < g_gt_ntex;) if (g_gt_tex[i].t == t) g_gt_tex[i] = g_gt_tex[--g_gt_ntex]; else i++; }
static void (*g_gt_upload)(void*, void*);
static void gt_upload(void* u, void* h) { g_gt_ntex = 0; if (g_gt_upload) g_gt_upload(u, h); }   /* some texture changed: written again */
static void gt_draw(void* u, const WiiPicaState* st, const WiiPicaVtx* v, unsigned nv, const uint16_t* idx, unsigned ni)
{
    if ((int64_t)g_soft->copies == g_soft->target) {
        GpuTraceDraw r; memset(&r, 0, sizeof r);
        for (int k = 0; k < WII_PICA_TEXUNITS; k++) r.tex[k] = k < st->ntex ? gt_tex(st->tex[k].tex) : 0;
        r.kind = GPU_TRACE_DRAW; r.nv = nv; r.ni = ni; r.st = *st;
        r.instr = g_xf_instr - g_gt_instr0;       /* 0: a draw of the CPU path (pass mode) */
        if (g_gt_x) { r.has_x = 1; r.x = *g_gt_x; r.x.xfm = NULL; memcpy(r.xfm, g_gt_x->xfm, sizeof r.xfm); }
        for (int k = 0; k < 4; k++) r.rect[k] = k == 0 ? g_soft->rect_x : k == 1 ? g_soft->rect_y : k == 2 ? g_soft->w : g_soft->h;
        gt_put(&r, sizeof r); gt_put(v, sizeof *v * nv); gt_put(idx, sizeof *idx * ni);
        if (ni & 1) { const uint16_t z = 0; gt_put(&z, 2); }
    }
    g_gt_instr0 = g_xf_instr;
    g_gt_draw(u, st, v, nv, idx, ni);
}
static void gt_copy(void* u, const WiiGxCopy* c, int drawn)
{
    if ((int64_t)g_soft->copies == g_soft->target) {
        GpuTraceCopy r; memset(&r, 0, sizeof r);
        r.kind = GPU_TRACE_COPY; r.c = *c; r.c.tex = NULL;
        if (c->tex) { r.tw = c->tex->w; r.th = c->tex->h; r.iw = c->tex->iw; r.ih = c->tex->ih; gt_forget(c->tex); }
        gt_put(&r, sizeof r);
    }
    g_gt_copy(u, c, drawn);
    if ((int64_t)g_soft->copies > g_soft->target) g_gt_done = 1;
}

int main(int argc, char** argv)
{
    if (argc < 4) { fprintf(stderr, "usage: gx_replay gx_dump.bin ram.bin out.ppm [--copy K]\n"); return 1; }
    long long k = -1;
    for (int i = 4; i < argc; i++) {
        if (i + 1 < argc && !strcmp(argv[i], "--copy")) k = atoll(argv[i + 1]);
        if (!strcmp(argv[i], "--thread")) g_thread = 1;
        if (!strcmp(argv[i], "--thread-small")) g_thread = 2;   /* 4 KB ring: the producer waits, pieces end at the ring end */
        if (!strcmp(argv[i], "--tev-check")) g_check = 1;
        if (i + 1 < argc && !strcmp(argv[i], "--vram")) g_vram = strcmp(argv[i + 1], "full") != 0;
        if (!strcmp(argv[i], "--per-frame")) g_per_frame = 1;
        if (i + 1 < argc && !strcmp(argv[i], "--fail-alloc")) { g_fail_alloc_arg = atoi(argv[i + 1]); g_report_tex = 1; }
        if (i + 1 < argc && !strcmp(argv[i], "--null")) g_null_mb = atof(argv[i + 1]);
        if (!strcmp(argv[i], "--tex-report")) g_report_tex = 1;
        if (!strcmp(argv[i], "--prof")) g_prof = 1;
        if (!strcmp(argv[i], "--prof-instr")) g_prof = 2;
        if (i + 1 < argc && !strcmp(argv[i], "--efb-row")) wii_gx_efb_row = (unsigned)atoi(argv[i + 1]);      /* 640: a full-screen copy fills its texture's rows */
        if (!strcmp(argv[i], "--rgba8-only")) wii_gx_opt_small_formats = 0;   /* every texture RGBA8 (A/B checks) */
        if (!strcmp(argv[i], "--slow-vtx")) wii_gx_opt_fast_vtx = 0;           /* the reference vertex path (A/B checks) */
        if (!strcmp(argv[i], "--vtx-check")) wii_gx_opt_vtx_check = 1;         /* fast path vs reference, every vertex */
        if (!strcmp(argv[i], "--no-runs")) wii_gx_opt_runs = 0;                /* one backend draw per GX draw (A/B) */
        if (!strcmp(argv[i], "--tri-hash")) g_tri_hash = 1;                    /* null mode: triangle hashes */
        if (i + 1 < argc && !strcmp(argv[i], "--poke") && g_npokes < 16) {
            unsigned f, a, v;
            if (sscanf(argv[i + 1], "%u:%x:%x", &f, &a, &v) == 3) { g_pokes[g_npokes].frame = f; g_pokes[g_npokes].addr = a; g_pokes[g_npokes++].val = (uint8_t)v; }
        }
        if (!strcmp(argv[i], "--trace")) g_trace = 1;
        if (i + 2 < argc && !strcmp(argv[i], "--owner")) { g_owner_x = atoi(argv[i + 1]); g_owner_y = atoi(argv[i + 2]); g_trace = 1; }
        if (g_trace) wii_gx_opt_runs = 0;      /* --trace / --owner: draw numbers per GX draw (one backend draw each) */
        if (i + 1 < argc && !strcmp(argv[i], "--efb-dir")) g_efb_dir = argv[i + 1];
        if (i + 1 < argc && !strcmp(argv[i], "--frames")) g_frames_dir = argv[i + 1];
        if (i + 1 < argc && !strcmp(argv[i], "--linear")) g_lin_cap = (long long)(atof(argv[i + 1]) * 1048576.0);
        if (i + 1 < argc && !strcmp(argv[i], "--budget")) g_budget_mb = atof(argv[i + 1]);
        if (i + 1 < argc && !strcmp(argv[i], "--xf")) { g_xf_on = 1; g_xf_path = argv[i + 1]; }
        if (!strcmp(argv[i], "--xf-check")) g_xf_check = 1;
        if (!strcmp(argv[i], "--xf-null")) g_xf_null = 1;
        if (!strcmp(argv[i], "--f24-fwd")) g_zmode = 0;
        if (!strcmp(argv[i], "--no-fold")) g_fold = 0;
        if (!strcmp(argv[i], "--separate")) wii_gx_opt_together = 0;            /* one array per vertex input (CIA 43) */
        if (!strcmp(argv[i], "--no-chunks")) g_chunks = 0;                      /* runs are drawn whole (CIA 40) */
        if (!strcmp(argv[i], "--no-order")) wii_gx_opt_order = 0;               /* kept runs in the game's order (CIA 44) */
        if (!strcmp(argv[i], "--no-unify")) wii_gx_opt_unify = 0;               /* equal vertices keep their own indices (CIA 40) */
        if (!strcmp(argv[i], "--no-cullface")) wii_gx_opt_cullface = 0;         /* both sides of every triangle (CIA 40) */
        if (!strcmp(argv[i], "--no-skip")) wii_gx_opt_skip = 0;                 /* every run, copy and clear (A/B) */
        if (!strcmp(argv[i], "--no-cull")) g_cull = 0;
        if (i + 1 < argc && !strcmp(argv[i], "--leave-out")) g_leave = (uint32_t)atoi(argv[i + 1]) * 2u + 1u;
        if (!strcmp(argv[i], "--boxes")) wii_gx_opt_boxes = 1;
        if (i + 1 < argc && !strcmp(argv[i], "--f24")) pica_vsh_f24 = atoi(argv[i + 1]);   /* the shader in the real PICA's precision */
        if (i + 1 < argc && !strcmp(argv[i], "--gpu-trace")) g_gt_path = argv[i + 1];
        if (i + 1 < argc && !strcmp(argv[i], "--warm")) g_warm = atoi(argv[i + 1]);
        if (i + 1 < argc && !strcmp(argv[i], "--vcache")) g_vc_mb = atof(argv[i + 1]);
        if (!strcmp(argv[i], "--vc-check")) wii_gx_opt_vc_check = 1;
        if (i + 1 < argc && !strcmp(argv[i], "--xf-layout")) g_xf_layout = atoi(argv[i + 1]);
        if (!strcmp(argv[i], "--xf-fill")) {   /* missing attribute components: odd values instead of 0, 0, 0, 1 */
            static const float odd[4] = {77.25f, -3.5f, 12345.0f, 9.75f};
            memcpy(pica_attr_fill, odd, sizeof odd);
        }
    }
    if (g_xf_on) {
        char err[200];
        if (pica_shbin_load(&g_xf_sh, g_xf_path, 0, err, sizeof err)) { fprintf(stderr, "--xf %s: %s\n", g_xf_path, err); return 1; }
        if (wii_gx_xf_locate(&g_xf_loc, xf_get, NULL)) { fprintf(stderr, "--xf %s: uniforms missing or of the wrong size\n", g_xf_path); return 1; }
        pica_vsh_apply_consts(&g_xf_sh, &g_xf_u);
    }
    size_t dn, rn;
    uint8_t* d = slurp(argv[1], &dn);
    g_ram = slurp(argv[2], &rn);
    if (dn < 12 || memcmp(d, "WIIGXDMP", 8)) { fprintf(stderr, "%s: not a WIIGXDMP file\n", argv[1]); return 1; }
    if (rn > MEM1_MAP + MEM2_SIZE) { fprintf(stderr, "%s: %zu bytes, more than MEM1 map + MEM2\n", argv[2], rn); return 1; }
    if (rn < MEM1_MAP + MEM2_SIZE) {             /* a short RAM file (synthetic tests): the rest is zero */
        g_ram = realloc(g_ram, MEM1_MAP + MEM2_SIZE);
        memset(g_ram + rn, 0, MEM1_MAP + MEM2_SIZE - rn);
    }
    if (g_null_mb >= 0) {                        /* --null MB: wii_gx.c's own CPU work only (a backend that draws nothing,
                                                    texture budget MB like the 3DS) */
        WiiGxBackend be; memset(&be, 0, sizeof be);
        be.frame_begin = null_begin; be.draw = null_draw; be.copy = null_copy;
        be.tex_alloc = null_tex_alloc; be.tex_free = null_tex_free;
        if (g_lin_cap >= 0) {                    /* --linear MB in null mode too: the 3DS linear heap model */
            g_inner_alloc = be.tex_alloc; g_inner_free = be.tex_free; g_inner_begin = be.frame_begin; g_inner_copy = be.copy;
            be.tex_alloc = lin_alloc; be.tex_free = lin_free; be.frame_begin = lin_begin; be.copy = lin_copy;
        }
        if (g_tri_hash) wii_gx_debug_draw = tri_expect;
        xf_wrap(&be);
        wii_gx_init(&be, ram, (size_t)(g_null_mb * 1048576.0));
        g_fail_alloc = g_fail_alloc_arg;
        replay_timed(d, dn);
        if (g_lin_cap >= 0) printf("linear model: %llu allocations failed, %.1f MB held at the end\n", g_lin_failed, g_lin_held / 1048576.0);
        wii_gx_print_stats(stdout);
        xf_report();
        printf("null backend: %llu draws in %llu runs of identical state (%.1f draws per run)\n", g_null_draws, g_null_runs,
               g_null_runs ? (double)g_null_draws / g_null_runs : 0.0);
        printf("null backend: per frame peak %llu vertices (%.0f KB at %u B, frame %u), %llu indices (%.0f KB, frame %u); bad indices %llu\n",
               g_peak_nv, g_peak_nv * (double)sizeof(WiiPicaVtx) / 1024.0, (unsigned)sizeof(WiiPicaVtx), g_peak_nv_frame,
               g_peak_ni, g_peak_ni * 2.0 / 1024.0, g_peak_ni_frame, g_bad_idx);
        printf("null backend: EFB copy targets (VRAM, RGBA8, power of two): %u textures, peak %llu KB held at frame %u (%u then), %llu KB at the end\n",
               g_nct, g_ct_peak / 1024, g_ct_peak_frame, g_ct_peak_n, g_ct_cur / 1024);
        if (g_tri_hash)
            printf("triangle hash: backend %016llx (%llu triangles), expected %016llx (%llu triangles)\n", (unsigned long long)g_tri_got,
                   g_tri_got_n, (unsigned long long)g_tri_want, g_tri_want_n);
        wii_gx_shutdown();
        return 0;
    }
    if (g_frames_dir) {                          /* every frame, no other mode */
        WiiGxSoft s; WiiGxBackend be;
        wii_gx_soft_init(&s, WII_GX_SOFT_ALL); wii_gx_soft_backend(&s, &be);
        s.on_frame = on_frame;
        if (g_leave) { be.frame_begin = lv_begin; g_lv_copy = be.copy; be.copy = lv_copy; if (g_leave & 2) { g_lv_alloc = be.tex_alloc; be.tex_alloc = lv_alloc; be.efb_rows_same = 1; } }
        if (g_lin_cap >= 0) {
            g_inner_alloc = be.tex_alloc; g_inner_free = be.tex_free; g_inner_begin = be.frame_begin; g_inner_copy = be.copy;
            be.tex_alloc = lin_alloc; be.tex_free = lin_free; be.frame_begin = lin_begin; be.copy = lin_copy;
        }
        xf_wrap(&be);
        wii_gx_init(&be, ram, (size_t)(g_budget_mb * 1048576.0));
        replay_timed(d, dn);
        printf("%u frames\n", s.copies);
        if (g_leave) printf("left out %u, %u of them drawn after all; EFB made anew %u times\n", g_nleft, g_nmust, g_nanew);
        if (s.bad_index) printf("soft backend: %llu triangles with a bad index\n", (unsigned long long)s.bad_index);
        if (g_lin_cap >= 0) printf("linear model: %llu allocations failed, %.1f MB held at the end\n", g_lin_failed, g_lin_held / 1048576.0);
        wii_gx_print_stats(stdout);
        xf_report();
        wii_gx_shutdown(); wii_gx_soft_free(&s);
        return 0;
    }
    WiiGxSoft s; WiiGxBackend be;
    if (k < 0) {                                   /* pass 1: count the copies */
        wii_gx_soft_init(&s, -1); wii_gx_soft_backend(&s, &be);
        wii_gx_init(&be, ram, 64u << 20);
        replay_timed(d, dn);
        const uint32_t total = s.copies;
        wii_gx_shutdown(); wii_gx_soft_free(&s);
        printf("%u EFB->XFB copies\n", total);
        k += total;
        if (k < 0) { fprintf(stderr, "no such copy\n"); return 1; }
    }
    wii_gx_soft_init(&s, k); wii_gx_soft_backend(&s, &be);
    g_soft = &s;
    if (g_owner_x >= 0) { s.owner = calloc((size_t)WII_GX_SOFT_EFB_W * WII_GX_SOFT_EFB_H, sizeof *s.owner); g_watch = g_owner_y * WII_GX_SOFT_EFB_W + g_owner_x + 1; }
    be.frame_begin = check_frame_begin;
    g_soft_copy = be.copy; be.copy = dump_copy;
    if (g_vram >= 0) { g_vram_inner_free = be.tex_free; be.tex_free = vram_tex_free; }
    wii_gx_debug_draw = on_draw;
    if (g_gt_path) {
        const GpuTraceHead h = { {'G','P','U','T','R','A','C','4'}, sizeof(WiiPicaState), sizeof(WiiPicaVtx), sizeof(WiiGxXf), sizeof(WiiGxCopy) };
        if (!(g_gt = fopen(g_gt_path, "wb"))) { perror(g_gt_path); return 1; }
        gt_put(&h, sizeof h);
        g_gt_draw = be.draw; be.draw = gt_draw; g_gt_copy = be.copy; be.copy = gt_copy; g_gt_upload = be.tex_upload; be.tex_upload = gt_upload;
    }
    xf_wrap(&be);
    wii_gx_init(&be, ram, 64u << 20);
    replay(d, dn);
    if (g_gt && fclose(g_gt)) { perror(g_gt_path); return 1; }
    if (!s.frame) { fprintf(stderr, "copy %lld: not reached (%u copies)\n", k, s.copies); return 1; }
    FILE* f = fopen(argv[3], "wb");
    if (!f) { perror(argv[3]); return 1; }
    fprintf(f, "P6\n%d %d\n255\n", s.frame_w, s.frame_h);
    fwrite(s.frame, 1, (size_t)s.frame_w * s.frame_h * 3, f);
    fclose(f);
    printf("wrote %s: copy %lld (%dx%d), %llu triangles rasterized, %llu pixels\n", argv[3], k, s.frame_w, s.frame_h,
           (unsigned long long)s.tris_drawn, (unsigned long long)s.pixels);
    wii_gx_print_stats(stdout);
    xf_report();
    if (g_vram >= 0) printf("vram model: copies %llu stored, %llu without VRAM (%llu in this frame); free at the end %lld + %lld KB\n",
                            g_v_ok, g_v_lost, g_v_frame_lost, g_vfree[0] / 1024, g_vfree[1] / 1024);
    if (g_check) tev_report();
    if (s.owner) {
        for (int dy = -8; dy <= 8; dy += 4) {
            printf("owner y %d:", g_owner_y + dy);
            for (int dx = -8; dx <= 8; dx += 4) printf(" %d", s.owner[(size_t)(g_owner_y + dy) * WII_GX_SOFT_EFB_W + g_owner_x + dx] - 1);
            printf("\n");
        }
    }
    if (g_have_begin) {
        const WiiGxStats* e = wii_gx_stats();
        printf("in this frame:");
        for (int i = 0; i < WII_GX_APPROX_COUNT; i++)
            if (e->approx[i] != g_at_begin.approx[i]) printf(" [%s x%llu]", wii_gx_approx_names[i], (unsigned long long)(e->approx[i] - g_at_begin.approx[i]));
        printf(" draws %llu, display lists that do not parse %llu\n", (unsigned long long)(e->draws - g_at_begin.draws),
               (unsigned long long)(e->dl_unparsed - g_at_begin.dl_unparsed));
    }
    wii_gx_shutdown(); wii_gx_soft_free(&s);
    return 0;
}
