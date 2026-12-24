/* gx_citro.h - citro3d backend of wii_gx.h (3DS only), see gx_citro.c */
#ifndef GX_CITRO_H
#define GX_CITRO_H
#include <stdint.h>

/* wii_gx texture cache, linear memory (1-1: 3 MB -> 7772 decodes, 8 MB -> 934, 10 MB -> 288). 9 -> 8.5 MB in CIA 18:
 * the 384 KB index buffer is new and the title screen already ran out of linear memory (run 16: 0.3 MB free).
 * 8.5 -> 9.5 MB in CIA 19, with textures in the smallest exact PICA format (wii_gx_pick_format): the title needs
 * ~9.1 MB a frame (one 1024x1024 RGB5A3 = 4 MB as RGBA8), 8.5 thrashed (run 17: 7.3 failed allocations a frame).
 * Host model (gx_replay --null 9.5 --linear 12.5, 12.5 MB = linear free at start): fs, sp, world map (d150, zb150)
 * 0 failed allocations; 1-1 (l3) only at one scene change; 10.5 MB+ fails more (deferred frees need room).
 * CIA 39: the 9.5 MB were made for 12.5 MB of free linear memory; with the game's 178 MB memory mode at least 32 MB stayed free on
 * the 2DS (hardware run 8) and the scene's textures got smaller levels (a third more): 24 MB, less if less is free. */
#define GX_CITRO_TEX_BUDGET (24ul << 20)
#define GX_CITRO_TEX_LEAST (19ul * 512 * 1024)
#define GX_CITRO_TEX_SPARE (8ul << 20)    /* stays free beside the cache and the vertex pool: textures are freed two frames late */

typedef struct GxCitroStats {
    uint64_t frames_drawn, frames_skipped, draws, efb_copies;   /* frames_skipped: the GPU was still busy */
    uint64_t frames_frameskip;                    /* not drawn because of --gx-frameskip */
    uint64_t vbo_full, cmdbuf_full, tex_alloc_failed, copy_failed;   /* vbo_full: GX draws dropped, VBO full */
    uint64_t idx_full, quads_dropped, rebases;    /* draws dropped, index buffer full; quads (copies/clears/present)
                                                     dropped (VBO completely full); attribute base moves (wii_gx_batch) */
    uint64_t rt_created, rt_reused, rt_deleted, null_free;
    uint64_t gpu_draws;                           /* C3D_DrawElements calls for GX draws (after merging) */
    uint64_t xf_draws;                            /* of them GPU transform draws (one per run of GX draws) */
    uint64_t kind_draws[4], kind_verts[4];        /* xf draws by shader path (wii_xf_fold.h WII_XF_GENERAL / FAST / NORMAL / SKIN) */
    uint64_t relaid;                              /* xf draws whose inputs were copied together for the PICA (wii_xf_layout.h bad) */
    uint64_t culled_draws, culled_verts;          /* xf draws left out: their box is off screen; vertices: also of the parts left out */
    uint64_t pieces;                              /* xf draws as the GPU gets them: a draw of which only parts are visible is several */
    uint64_t direct_draws, direct_checked, direct_bad;   /* gx_direct.h: xf draws written without citro3d; --gx-direct-check:
                                                     compared with citro3d / of them different */
    uint64_t order_lists, order_draws, order_bad; /* --gx-order-check, frames sent in parts: gx_order.h, command lists and draws looked
                                                     through, faults the hardware would show and Azahar does not */
    uint32_t cmd_peak;                            /* most command buffer words a frame used */
    uintptr_t tex_lo, tex_hi;                     /* address range of the linear textures handed out */
    uint64_t fe_ticks, fe_n, flush_bytes;         /* frame ends: system ticks in them (flush + C3D_FrameEnd), count;
                                                     bytes of VBO + index buffer flushed (gx_citro.c frame_end) */
    uint64_t gpu_ready, gpu_waits, gpu_timeouts;  /* frame begins: GPU already done / done after a wait / still busy and
                                                     the game has no time to wait for it (that frame is skipped) */
    uint64_t late_skips;                          /* frames left out with a free GPU: the game was behind (gx_stream.h) */
    uint64_t lists, streamed; double span_ms, tail_ms;    /* streaming: command lists; frames; ms from the first list to the
                                                     picture, ms from the frame's end to the picture (sums over the frames) */
    uint64_t overlapped, drains, drains_full;     /* frames begun while the GPU still drew the last one; the queue started anew, ... because something needed it (full, pool, probe) */
    double drain_ms; uint64_t begin_ticks;        /* time of all restarts; of all frame begins (system ticks) */
    uint64_t px_reads, px_late;                   /* small EFB copies read back for the CPU (wii_gx.h want_px); of them not possible at that time */
    uint64_t use_checked, use_bad;                /* --gx-use-check: memory a draw read, looked at again when its frame is finished / changed by then */
    double gpu_wait_ms;                           /* total time waited at frame begins */
    double gpu_ms, gpu_ms_max; uint64_t gpu_n;    /* GPU time per drawn frame (C3D_GetDrawingTime): sum, longest, count */
    double res_ms[2]; uint64_t res_n[2]; uint32_t res_ups, res_downs; float res_cost;      /* ... at 320 and at 512 pixels a row; changes; gx_res.h cost */
    uint32_t stay[4], unseen;                     /* gx_show.h: pictures that stayed 1, 2, 3, more refreshes; finished but never on the screen */
    uint32_t linear_free;                         /* bytes, looked at every 256 frames by the thread that uses the linear heap */
    double slack_ms, lcd_hz, vi_hz;               /* ... shortest wait of a picture for its refresh; the screen's rate, the game's */
} GxCitroStats;

/* Run switches (args.txt "--gx-..." options, taken out by main.c before the launcher sees the arguments):
 *   --gx-ab           A/B test: merging OFF in retraces [600k, 600k+600) with k odd, ON with k even (main.c)
 *   --gx-nomerge      one GPU draw per GX draw (CIA 12 behaviour; CIA 13 merged draws with an identical state)
 *   --gx-merge        always merge (no alternation)
 *   --gx-nocopy       EFB -> texture copies not done on the GPU: copy textures stay grey (0x80)
 *   --gx-rgba8        every texture RGBA8 (CIA 18 behaviour; CIA 19 stores the smallest exact PICA format)
 *   --gx-slow-vtx     every vertex through wii_gx.c's reference path (CIA 19 behaviour; CIA 20 has the fast path)
 *   --gx-no-runs      one backend draw per GX draw (CIA 19 behaviour; CIA 20 merges consecutive same-format draws)
 *   --gx-cpu-xf       vertex transform on the CPU (CIA 20 behaviour; CIA 21 transforms on the GPU, gx_xf.v.pica), no test
 *   --gx-frameskip N  draw only every (N+1)th frame (the game still runs every frame; skipped frames only decode GX
 *                     state, no vertices, no textures; EFB copies of skipped frames are missing: stale effects)
 *   --gx-copy-full    EFB copy textures at full GX size (CIA 31: 1-1 grey, VRAM too small) instead of at most 512x256
 *   --gx-wait MS      frame begin waits up to MS for the GPU (default 25; 0 = skip the frame at once, CIA 30)
 *   --gx-probe-save   the periodic probes also write the top LCD buffers to probe/ (slow on the 2DS: ~14 s freezes)
 *   --gx-budget MB    wii_gx texture cache budget (default GX_CITRO_TEX_BUDGET)
 *   --gx-z-exact      depth range not pulled inside the clip volume (CIA 27 behaviour; gx_zrange.h, hardware run 5)
 *   --gx-z-forward    depth not reversed (CIA 38: torn map markers on the 2DS; gx_zrange.h, hardware run 8)
 *   --gx-res N        320 or 512 pixels a row all the time; else by the GPU's time (gx_res.h)
 *   --gx-measure-at N measures at retrace N where the GPU's time goes in the scene (gx_probe.h); on the 3DS also: a finger on the lower screen for 0.8 s
 *   --gx-separate     an array for each vertex value instead of all of a vertex together (CIA 43)
 *   --gx-no-pace      pictures go to the screen the moment they are finished, the game runs at 59.94 Hz (CIA 42)
 *   --gx-no-wide      the top screen in 400 columns instead of 800 (CIA 41)
 *   --gx-efb-full     the EFB in 512x512 pixels (CIA 38) instead of 320x264
 *   --gx-no-fold      every GPU-transform draw through the shader's general path (CIA 38), no start-up test
 *   --gx-no-cull      also draws runs that are wholly off screen (CIA 38)
 *   --gx-no-redo      a left-out frame is never drawn after all (wii_gx.h wii_gx_opt_redo; CIA 38)
 *   --gx-no-seams     no smaller levels for a cut-out that repeats (wii_gx.h wii_gx_opt_seams; CIA 44)
 *   --gx-no-order     kept runs with their vertices in the game's order (wii_xf_order.h; CIA 44)
 *   --gx-copy-one     one texture for each address the EFB is copied to, whatever its sizes (wii_gx.h wii_gx_opt_copy_two; CIA 44)
 *   --gx-no-mips      textures without smaller levels (wii_gx.h wii_gx_opt_mips; CIA 38)
 *   --gx-no-stream    the GPU gets a frame at its end (CIA 38), not in parts while it is decoded (gx_stream.h)
 *   --gx-one-frame    a frame begins only when the GPU has finished the last one (CIA 39; gx_frames.h)
 *   --gx-no-bench     does not measure at the start what the GPU's work costs (gx_bench.h)
 *   --gx-no-chunks    a run of which a part is on screen is drawn whole; --gx-no-unify: equal vertices keep their own indices (CIA 40)
 *   --gx-no-cullface  draws both sides of every triangle, whatever the game's cull mode (CIA 40)
 *   --gx-no-skip      also draws what changes nothing: unchanged light maps, empty copies, ... (wii_gx.h wii_gx_opt_skip; CIA 39)
 *   --gx-use-check    test: what a draw reads must be the same when the GPU has finished its frame
 *   --gx-slow-gpu MS  test: each picture takes the GPU at least MS (Azahar's takes no time: two frames never overlap there)
 *   --gx-no-bisect    no start-up test of the GPU transform (gx_variant.h, on the wrist-strap screen)
 *   --gx-partial-flush  frame end cleans only the frame's VBO + index ranges from the CPU caches (CIA 29 default;
 *                     default again: the whole linear heap, citro3d's way; run 6 log: the present path is 0.3% of GX time)
 *   --gx-fake-stop N  test: after N drawn frames as if the GPU had stopped (gx_citro_gpu_stuck, gx_variant.h)
 *   --gx-layout N     input layout of the GPU-transform draws (wii_xf_layout.h, 0-3; main.c start-up test otherwise) */
extern int gx_citro_opt_merge, gx_citro_opt_copies, gx_citro_opt_ab, gx_citro_opt_zin, gx_citro_opt_bisect, gx_citro_opt_fullflush;
extern int gx_citro_opt_zrev, gx_citro_opt_efbfull, gx_citro_opt_res, gx_citro_opt_wide, gx_citro_opt_fold, gx_citro_opt_cull, gx_citro_opt_chunks, gx_citro_opt_stream, gx_citro_opt_two;
extern int gx_citro_opt_use_check;
extern unsigned gx_citro_opt_measure_at;           /* --gx-measure-at N: at retrace N */
void gx_citro_measure(void);                      /* gx_probe.h: where the GPU's time goes in this scene, into the log. Any thread */
extern int gx_citro_opt_bench, gx_citro_opt_pace;
unsigned gx_citro_vi_ns(void);    /* the game's retrace period now (gx_show.h gxs_period), 0: the Wii's */
void gx_citro_bench(void);        /* once, before the first frame: what the GPU's work costs, one line in the log */
extern int gx_citro_opt_layout;   /* wii_xf_layout.h layout of the GPU-transform draws (main.c start-up test) */
extern int gx_citro_opt_direct;   /* 1: gx_direct.c writes the GPU-transform draws, 0: citro3d (gx_variant.h tries both) */
extern unsigned gx_citro_opt_budget_mb, gx_citro_opt_frameskip;
extern int gx_citro_opt_wait, gx_citro_opt_probe_save, gx_citro_opt_copysmall;
extern unsigned gx_citro_opt_probe_every;    /* --gx-probe-every N: retraces between two probes (300; looked at every 60) */
int gx_citro_screen(void);       /* once, after the options, before the first frame. 0: no picture possible */
int gx_citro_option(const char* arg, const char* next);   /* 1 / 2 = arguments used, 0 = not a --gx- option */
/* Asks for a GPU readback at the next frame begin (the GPU is idle then): mean colour / lit pixels of the top
 * render target (the last presented picture), the EFB texture and every EFB copy target; one log line each. */
void gx_citro_probe(unsigned retrace);
/* Picture content of the probe asked for at `retrace` (its first LCD buffer): pixels neither black nor the colour of
 * the screen centre; 0 = one flat colour (clear colour only); -1 = that probe has not run (yet). */
int gx_citro_probe_content(unsigned retrace);
/* The probe of `retrace` (one of the last 8): 1 and its content (see above) and 40x24 block signature of the top LCD
 * (mean (B+G+R)/3 per 10x10 pixels, index column-block * 24 + row-block), 0 if it has not run. */
#define GX_CITRO_SIG_N (40 * 24)
int gx_citro_probe_result(unsigned retrace, int* content, uint8_t sig[GX_CITRO_SIG_N]);

/* C3D_Init, shader, EFB / screen targets; sets wii_launcher_gx_backend. 0 = ok, < 0 = step that failed. */
int gx_citro_init(void);
int gx_citro_active(void);
/* 1: the GPU got a frame more than 1.5 s ago and never finished it (it stopped: no picture any more; the game goes on) */
int gx_citro_gpu_stuck(void);
/* Before exit(): ends an open frame and shuts citro3d down (C3D_Fini). Call with the GX thread stopped. */
void gx_citro_exit(void);
/* frames shown on the top screen so far (one per EFB->XFB copy that is drawn); written by the GX thread,
   read by main.c's FPS counter (aligned 32-bit: a torn read is impossible, a stale one is harmless) */
extern volatile unsigned gx_citro_frames_shown;
void gx_citro_print_map(void* file /* FILE* */);
const GxCitroStats* gx_citro_stats(void);
#endif
