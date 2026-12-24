/* gx_tail.c - the last FRAMES frames of a GP stream dump as a dump of its own: the GX registers at the cut come first, as commands. A check
 * that needs only the last frames then reads some MB instead of hundreds. Not kept: what EFB copies before the cut held.
 *   gx_tail DUMP RAM OUT FRAMES        (RAM: the same file goes with the new dump) */
#include "../wii_gx.c"
static uint8_t* g_ramb; static size_t g_rn;
static uint32_t g_tl[1024][2];               /* per tmem: BP 0x64, 0x65 of its last load */
static const uint8_t* ram(uint32_t a, uint32_t n)
{
    if (wii_gx_ram_kind == WII_GX_RAM_TLUT) { const uint32_t v = G.bp[0x65]; g_tl[v & 0x3FF][0] = G.bp[0x64]; g_tl[v & 0x3FF][1] = v; }
    const uint32_t o = vc_offset(a);
    return (uint64_t)o + n <= g_rn ? g_ramb + o : NULL;
}
static uint8_t* slurp(const char* p, size_t* n, size_t least)
{
    FILE* f = fopen(p, "rb");
    if (!f) { perror(p); exit(1); }
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); rewind(f);
    uint8_t* b = calloc(1, *n > least ? *n : least);
    if (!b || fread(b, 1, *n, f) != *n) { perror(p); exit(1); }
    fclose(f);
    return b;
}
static uint8_t* g_o; static size_t g_on, g_oc;
static void put(const void* p, size_t n) { g_o = grow(g_o, &g_oc, g_on + n, 1); memcpy(g_o + g_on, p, n); g_on += n; }
static void p8(unsigned v) { const uint8_t b = (uint8_t)v; put(&b, 1); }
static void p32(uint32_t v) { p8(v >> 24); p8(v >> 16 & 255); p8(v >> 8 & 255); p8(v & 255); }
static void bpw(unsigned r, uint32_t v) { p8(0x61); p32(r << 24 | (v & 0xFFFFFF)); }
static int no_frame(void* u) { (void)u; return 0; }
int main(int argc, char** argv)
{
    if (argc != 5) { fprintf(stderr, "gx_tail DUMP RAM OUT FRAMES\n"); return 2; }
    size_t n;
    uint8_t* d = slurp(argv[1], &n, 0);
    g_ramb = slurp(argv[2], &g_rn, 0x01E00000u + 0x04000000u); g_rn = 0x01E00000u + 0x04000000u;
    WiiGxBackend be; memset(&be, 0, sizeof be); be.frame_begin = no_frame;
    wii_gx_opt_redo = 0;
    uint64_t total = 0; size_t cut = 0;
    for (int pass = 0; pass < 2 && !cut; pass++) {
        memset(g_tl, 0, sizeof g_tl);
        wii_gx_init(&be, ram, 1u << 20);
        for (size_t o = 12; o + 16 <= n; ) {
            const uint32_t t = be32(d + o);
            const size_t len = be32(d + o + 12);
            if (o + 16 + len > n) break;
            if (t == 1) wii_gx_run(d + o + 16, len);
            o += 16 + len;
            if (pass && !G.carry_len && G.stats.frames + (uint64_t)atoi(argv[4]) >= total) { cut = o; break; }
        }
        if (!pass) total = G.stats.frames;
    }
    if (!cut) { fprintf(stderr, "no place to cut\n"); return 1; }
    /* the registers */
    for (unsigned i = 0; i < 256; i++) if (G.cp[i]) { p8(0x08); p8(i); p32(G.cp[i]); }
    for (unsigned a = 0; a < XF_SIZE; a += 16) { p8(0x10); p32(15u << 16 | a); for (unsigned k = 0; k < 16; k++) p32(G.xf[a + k]); }
    for (unsigned i = 0; i < 1024; i++) if (g_tl[i][1]) { bpw(0x64, g_tl[i][0]); bpw(0x65, g_tl[i][1]); }
    for (unsigned i = 0; i < 256; i++) if (i != 0x52 && i != 0x65 && i != 0x66 && i != 0xFE && i != 0x45 && !(i >= 0xE0 && i <= 0xE7)) bpw(i, G.bp[i]);
    for (unsigned i = 0; i < 8; i++) { bpw(0xE0 + i, G.bp[0xE0 + i] & 0x7FFFFF); if (G.kregs[i]) bpw(0xE0 + i, G.kregs[i]); }
    while (g_on % 32) p8(0);
    FILE* f = fopen(argv[3], "wb");
    if (!f) { perror(argv[3]); return 1; }
    uint8_t h[16]; memset(h, 0, sizeof h); h[3] = 1; for (int i = 0; i < 4; i++) h[12 + i] = (uint8_t)(g_on >> (24 - 8 * i));
    fwrite(d, 1, 12, f); fwrite(h, 1, 16, f); fwrite(g_o, 1, g_on, f); fwrite(d + cut, 1, n - cut, f);
    if (fclose(f)) { perror(argv[3]); return 1; }
    printf("%s: %llu frames, the last %llu kept, %.1f MB\n", argv[3], (unsigned long long)total, (unsigned long long)(total - G.stats.frames), (double)(n - cut) / 1048576.0);
    return 0;
}
