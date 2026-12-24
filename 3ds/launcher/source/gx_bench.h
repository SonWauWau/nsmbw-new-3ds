/* gx_bench.h - what the GPU's work costs, measured once at the start (part of gx_citro.c, after its init; 2026-12-23).
 * Up to CIA 40 the price of a vertex, a triangle, a draw and a pixel was only fitted from the game's own frames (~0.27 us a vertex on
 * the 2DS, more than the shader explains). Here each is alone: small frames of one kind of work, timed by citro3d from the start of
 * the command list to the GPU's last interrupt, the shorter of two. Azahar has no GPU time: there the numbers mean nothing.
 * About 0.2 s; --gx-no-bench leaves it out. Uses the vertex and index buffers before the first frame needs them. */
#define BENCH_TRIS 6000u
enum { BE_EMPTY, BE_OWN, BE_SHARED, BE_SAME, BE_CULLED, BE_SMALL, BE_DRAWS, BE_FILL, BE_FILL_TEX, BE_FILL_BLEND, BE_FILL_FAIL, BE_APART, BE_FAR, BE_APART_FAR, BE_SHRUNK1, BE_SHRUNK2, BE_SHRUNK4, BE_SHRUNK8,
       BE_RGBA4, BE_VRAM4, BE_LEVELS8, BE_AGAIN6, BE_AGAIN12, BE_AGAIN18, BE_AGAIN36, BE_N };
#define BENCH_AGAIN 6000u                /* indices of BE_AGAIN*: blocks of so many vertices, each block twice: does the GPU still have them? */
static C3D_Tex g_bench_tex[3];           /* 256 x 256: RGB8 with two smaller levels in linear memory, as the game's have; RGBA8; RGBA8 in VRAM */
static int bench_begin(void)
{
    const u64 t = svcGetSystemTick();
    while (!C3D_FrameBegin(C3D_FRAME_NONBLOCK)) {
        if (svcGetSystemTick() - t > (u64)(0.3 * SYSCLOCK_ARM11)) return 0;
        svcSleepThread(100 * 1000);
    }
    return 1;
}
static void bench_matrix(float dx)
{
    C3D_Mtx m;
    Mtx_Identity(&m);
    m.r[0].w = dx;
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, C.loc.proj, &m);
}
static void bench_draw(int what)          /* C.ibo: 3 * BENCH_TRIS own indices, as many shared ones, as many of one triangle, a rectangle */
{
    const u16* const own = C.ibo; const u16* const shared = own + 3 * BENCH_TRIS; const u16* const same = shared + 3 * BENCH_TRIS; const u16* const rect = same + 3 * BENCH_TRIS;
    const u16* const far = rect + 6; const u16* const shrunk = far + 3 * BENCH_TRIS; const u16* const again = shrunk + 4 * 6;
    const int read = what >= BE_SHRUNK1 && what <= BE_LEVELS8, fill = (what >= BE_FILL && what <= BE_FILL_FAIL) || read, n = (int)(3 * BENCH_TRIS);
    simple_env(what == BE_FILL_TEX || read, 0x40808080);
    C3D_Tex* const t = what == BE_RGBA4 ? &g_bench_tex[1] : what == BE_VRAM4 ? &g_bench_tex[2] : &g_bench_tex[0];
    if (read) t->maxLevel = what == BE_LEVELS8 ? 2 : 0;
    C3D_TexBind(0, read ? t : &C.dummy);
    if (what == BE_APART || what == BE_APART_FAR) {      /* the same vertices, an array for each of their five values */
        const u8* p = (const u8*)(C.vbo + 3 * BENCH_TRIS + 4);
        static const u8 size[5] = {16, 4, 8, 8, 8};
        C3D_BufInfo* const bi = C3D_GetBufInfo();
        BufInfo_Init(bi);
        for (unsigned k = 0; k < 5; k++) { BufInfo_Add(bi, p, size[k], 1, k); p += size[k] * 3 * BENCH_TRIS; }
    } else op_set_base(NULL, C.vbo);
    C3D_DepthTest(true, what == BE_FILL_FAIL ? GPU_NEVER : GPU_ALWAYS, what == BE_FILL_FAIL ? GPU_WRITE_ALL : GPU_WRITE_COLOR);
    if (what == BE_FILL_BLEND) C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
    if (what == BE_CULLED) C3D_CullFace(GPU_CULL_FRONT_CCW);
    if (what == BE_FAR || what == BE_APART_FAR) { bench_matrix(4.0f); C3D_DrawElements(GPU_TRIANGLES, n, C3D_UNSIGNED_SHORT, far); return; }
    bench_matrix(fill || what == BE_CULLED || what == BE_SMALL ? 0.0f : 4.0f);       /* 4: past the right edge */
    if (what == BE_EMPTY) C3D_DrawElements(GPU_TRIANGLES, 3, C3D_UNSIGNED_SHORT, own);
    else if (what == BE_OWN || what == BE_APART) C3D_DrawElements(GPU_TRIANGLES, n, C3D_UNSIGNED_SHORT, own);
    else if (what == BE_SAME) C3D_DrawElements(GPU_TRIANGLES, n, C3D_UNSIGNED_SHORT, same);
    else if (what == BE_DRAWS) for (int i = 0; i < 500; i++) C3D_DrawElements(GPU_TRIANGLES, 3, C3D_UNSIGNED_SHORT, own + 3 * i);
    else if (what >= BE_AGAIN6) C3D_DrawElements(GPU_TRIANGLES, BENCH_AGAIN, C3D_UNSIGNED_SHORT, again + (what - BE_AGAIN6) * BENCH_AGAIN);
    else if (read) {
        const int k = what <= BE_SHRUNK8 ? what - BE_SHRUNK1 : what == BE_LEVELS8 ? 3 : 2;
        for (int i = 0; i < 2; i++) C3D_DrawElements(GPU_TRIANGLES, 6, C3D_UNSIGNED_SHORT, shrunk + 6 * k);
    }
    else if (fill) for (int i = 0; i < 10; i++) C3D_DrawElements(GPU_TRIANGLES, 6, C3D_UNSIGNED_SHORT, rect);
    else C3D_DrawElements(GPU_TRIANGLES, n, C3D_UNSIGNED_SHORT, shared);
}
void gx_citro_bench(void)
{
    static const char* const name[BE_N] = {"nothing", "6000 triangles off screen, 18000 vertices", "the same with 6002 vertices", "one triangle 6000 times", "6000 facing away", "6000 small ones", "500 draws",
                                           "10 full pictures", "10 textured", "10 blended", "10 behind something",
                                           "18000 vertices, an array for each value", "18000 vertices all over the memory", "both",
                                           "2 full pictures of a 256x256 texture as large as it is", "2 times smaller", "4 times", "8 times", "4 times, 32 bits a texel", "the same from VRAM", "8 times with smaller levels",
                                           "6000 indices, each vertex again after 6", "after 12", "after 18", "after 36"};
    if (!C.on || !gx_citro_opt_bench || 6 * BENCH_TRIS + 8 + 16 > VBO_VERTS || 12 * BENCH_TRIS + 6 + 24 + 4 * BENCH_AGAIN > IBO_INDICES) return;
    static const C3D_TexInitParams tp[3] = {{ .width = 256, .height = 256, .maxLevel = 2, .format = GPU_RGB8, .type = GPU_TEX_2D, .onVram = false }, { .width = 256, .height = 256, .format = GPU_RGBA8, .type = GPU_TEX_2D, .onVram = false },
                                            { .width = 256, .height = 256, .format = GPU_RGBA8, .type = GPU_TEX_2D, .onVram = true }};
    for (int i = 0; i < 3; i++) {
        if (!C3D_TexInitWithParams(&g_bench_tex[i], NULL, tp[i])) {
            printf("3DS: GPU costs: no room for the textures\n");
            while (i-- > 0) C3D_TexDelete(&g_bench_tex[i]);
            return;
        }
        C3D_TexSetWrap(&g_bench_tex[i], GPU_REPEAT, GPU_REPEAT);
        if (!tp[i].onVram) { memset(g_bench_tex[i].data, 128, C3D_TexCalcTotalSize(g_bench_tex[i].size, g_bench_tex[i].maxLevel)); C3D_TexFlush(&g_bench_tex[i]); }      /* (in VRAM: whatever is there) */
    }
    /* a band of triangles of about 2 x 2 pixels, wound against the clock; vertex 3 t + k = corner k of triangle t; the shared ones: rows of
       a strip in the first 6002 vertices would need other places, so the corners are laid out as strip vertices: v and v + 1, v + 2 */
    WiiPicaVtx* const v = C.vbo;
    memset(v, 0, (3 * BENCH_TRIS + 4) * sizeof *v);
    for (unsigned i = 0; i < 3 * BENCH_TRIS; i++) {
        v[i].pos[0] = -0.95f + 1.9f * (float)(i / 2 % 150) / 150; v[i].pos[1] = -0.95f + 1.9f * (float)(i / 300) / 60 + (i & 1 ? 0.015f : 0.0f);
        v[i].pos[2] = -0.5f; v[i].pos[3] = 1; memset(v[i].col, 255, 4);
    }
    for (unsigned k = 0; k < 4; k++) { WiiPicaVtx* q = &v[3 * BENCH_TRIS + k]; q->pos[0] = k == 1 || k == 2 ? 1 : -1; q->pos[1] = k >= 2 ? 1 : -1; q->pos[2] = -0.5f; q->pos[3] = 1; for (int u = 0; u < 3; u++) { q->tc[u][0] = 20.0f * q->pos[0]; q->tc[u][1] = 16.5f * q->pos[1]; } }     /* 8 texels of 64 a pixel */
    u16* o = C.ibo;
    for (unsigned i = 0; i < 3 * BENCH_TRIS; i++) *o++ = (u16)i;
    for (unsigned t = 0; t < BENCH_TRIS; t++) { *o++ = (u16)t; *o++ = (u16)(t + 2 - (t & 1)); *o++ = (u16)(t + 1 + (t & 1)); }
    for (unsigned t = 0; t < BENCH_TRIS; t++) { *o++ = 0; *o++ = 2; *o++ = 1; }
    static const u8 r[6] = {0, 1, 2, 0, 2, 3};
    for (int k = 0; k < 6; k++) *o++ = (u16)(3 * BENCH_TRIS + r[k]);
    for (unsigned i = 0; i < 3 * BENCH_TRIS; i++) *o++ = (u16)(i * 7919u % (3 * BENCH_TRIS));       /* (prime: each once) */
    /* a texture read at 1, 2, 4, 8 texels a pixel: four rectangles behind the separate arrays */
    for (unsigned s = 0; s < 4; s++) {
        WiiPicaVtx* const q = &v[6 * BENCH_TRIS + 8 + 4 * s];
        memcpy(q, &v[3 * BENCH_TRIS], 4 * sizeof *q);
        for (unsigned k = 0; k < 4; k++) { q[k].tc[0][0] = (k == 1 || k == 2) ? (float)(efb_pix_w() << s) / 256.0f : 0.0f; q[k].tc[0][1] = k >= 2 ? (float)(efb_pix_h() << s) / 256.0f : 0.0f; }
        for (int k = 0; k < 6; k++) *o++ = (u16)(6 * BENCH_TRIS + 8 + 4 * s + r[k]);
    }
    static const u8 apart[4] = {6, 12, 18, 36};
    for (unsigned s = 0; s < 4; s++) for (unsigned i = 0; i < BENCH_AGAIN; i++) *o++ = (u16)(i / (2u * apart[s]) * apart[s] + i % apart[s]);
    u8* a = (u8*)(v + 3 * BENCH_TRIS + 4);
    for (unsigned i = 0; i < 3 * BENCH_TRIS; i++, a += 16) memcpy(a, v[i].pos, 16);
    for (unsigned i = 0; i < 3 * BENCH_TRIS; i++, a += 4) memcpy(a, v[i].col, 4);
    for (unsigned u = 0; u < 3; u++) for (unsigned i = 0; i < 3 * BENCH_TRIS; i++, a += 8) memcpy(a, v[i].tc[u], 8);
    double ms[BE_N];
    for (int k = 0; k < BE_N; k++) ms[k] = 1e9;
    const u64 t0 = svcGetSystemTick();
    int last = -1;
    for (int i = 0; i <= 2 * BE_N; i++) {        /* the time of a frame is known at the next one's begin */
        if (!bench_begin()) { printf("3DS: GPU costs: the GPU did not finish (%s)\n", last < 0 ? "start" : name[last]); return; }
        if (last >= 0) { const double g = C3D_GetDrawingTime(); if (g < ms[last]) ms[last] = g; }
        last = i < 2 * BE_N ? i % BE_N : -1;
        draw_on_efb();
        bench_draw(last < 0 ? BE_EMPTY : last);
        C3D_FrameEnd(0);
    }
    if (bench_begin()) { draw_on_efb(); C3D_FrameEnd(0); }       /* the last one has finished too */
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, C.loc.proj, &C.efb_mtx);
    op_set_base(NULL, C.vbo);
    for (int i = 0; i < 3; i++) C3D_TexDelete(&g_bench_tex[i]);
    C.state_valid = 0;
    printf("3DS: GPU costs in ms (%d x %d pixels, %.0f ms for all):", efb_pix_w(), efb_pix_h(), (double)(svcGetSystemTick() - t0) * 1000.0 / SYSCLOCK_ARM11);
    for (int k = 0; k < BE_N; k++) printf(" %s %.2f%s", name[k], ms[k], k + 1 < BE_N ? "," : "\n");
}
