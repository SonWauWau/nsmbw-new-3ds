/*
 * 3DS launcher main (CIA, New 3DS 178 MB mode; see nsmbw.rsf). Runs the same launcher body as the host
 * (wii_launcher.cpp, wii_launcher_main). Graphics: the game's GX stream drawn by citro3d on the top screen
 * (wii_gx.c + gx_citro.c; if its setup fails the run goes on without a picture). No audio yet.
 *
 * SD card layout (wauwau copies HIS OWN files with 3ds/launcher/make_sd.sh; no game data is in the CIA, but
 * the CIA holds code translated from his main.dol: keep the CIA private too):
 *   sdmc:/nsmbw/main.dol   sdmc:/nsmbw/disc/ (private_disc)   sdmc:/nsmbw/rels/ (private_rels)
 *   sdmc:/nsmbw/nand/ (private_nand)   sdmc:/nsmbw/saves/ (created)   sdmc:/nsmbw/args.txt (optional)
 * Output: sdmc:/nsmbw/log.txt (everything the host launcher prints to stdout), bottom screen: heartbeat
 * every 60 guest retraces + the stop line. START + SELECT stops the run (exit 17); after a stop START exits.
 *
 * args.txt (optional): launcher options separated by whitespace or newlines, e.g. "--timeout 300 --press A@300".
 * Without it: DEFAULT_ARGS below (title -> World 1 map -> 1-1 input script of rerun_all.sh, no time limit).
 */
#include "wii_gxthread.h"
#include "wii_gxfifo.h"
#include "wii_mem.h"
#include <3ds.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include "inside.h"
#include <malloc.h>
#include "wii_launcher.h"
#include "wii_hooks.h"
#include "wii_prof.h"
#include "wii_hle.h"
#include "gx_citro.h"
#include "pad_map.h"
#include "pad_tilt.h"
#include "snd_ndsp.h"
#include "wii_audio.h"
#include "wii_ax.h"
#include "wii_axthread.h"
#include "wii_dvdthread.h"
#include "wii_irq.h"
#include "hw_pick.h"
#include "gx_variant.h"
#include "wii_input_script.h"
#include "wii_gx.h"
#include "wii_words.h"
#include "wii_sampler.h"
#include "wii_modules.h"
#ifdef WII_FLAT_RAM
#include "wii_fast.h"
#endif
#include "wii_logfile.h"
#include <sys/iosupport.h>
#include <sys/stat.h>

u32 __stacksize__ = 512 * 1024;                    /* main thread = guest boot fiber (libctru puts it on the heap) */
/* Heap split. libctru 2.7.0's default (__system_allocateHeaps, read from its disassembly) makes the heap = all free
 * memory - the linear heap. In the 178 MB mode with ~38 MB of code that was 0x07FEE000 bytes from 0x08000000, past
 * the initial main-thread stack at the top of the heap range (0x10000000 - rsf StackSize 0x40000): Azahar refused
 * ("Trying to allocate already allocated memory") and libctru panicked before main (2nd Azahar run, 2026-12-12).
 * So the heap size is fixed below that stack, and the linear heap gets the rest (libctru: linear 0 -> remainder).
 * tools/heap_split.py checks both against the CIA's exheader at every build. */
/* 96 MB (was 118, 2026-12-14): on the New 2DS XL the kernel refuses heap above 0x0E000000 (svcControlMemory
 * 0xE0E01BFD = OUT_OF_RANGE from 97 MB on; Azahar allowed 118). So the heap holds guest RAM (MEM1 map 30 MB + MEM2
 * 52 MB, wii_mem.h) + the runtime (~10 MB on the world map), and the linear heap (~41 MB, the rest of the 178 MB mode)
 * holds the GPU buffers (~15 MB) + the REL module buffers (11.6 MB) + the GX thread ring (1 MB), see main(). */
u32 __ctru_heap_size = 96 * 1024 * 1024;           /* 0x08000000-0x0E000000 */
u32 __ctru_linear_heap_size = 0;                   /* the rest: ~12.9 MB with this code size (framebuffers, later GPU/DSP) */

/* Own __system_allocateHeaps (overrides libctru 2.7.0's weak one; same steps, read from its disassembly: COMMIT
 * resource limit - current -> free; heap at 0x08000000 (MEMOP_ALLOC), linear heap (MEMOP_ALLOC_LINEAR), mappableInit,
 * fake_heap_start/end). Difference: a failed allocation does NOT svcBreak. First run on a New 2DS XL (CIA 21) died
 * in libctru's version: the 118 MB heap allocation failed although the limit check passed (HANDOFF 2026-12-13).
 * Here every number and result code is kept in g_start_mem, the heap / linear heap shrink by 1 MB until the kernel
 * accepts them, and main() prints it all (screen + log) and stops if the heap is smaller than asked for.
 * Runs before newlib / libctru init: no malloc, no printf, no services. */
extern u32 __ctru_heap, __ctru_linear_heap;
extern char* fake_heap_start;
extern char* fake_heap_end;
void mappableInit(u32 addrMin, u32 addrMax);
static struct {
    s64 limit, used;              /* COMMIT resource limit and current value */
    s64 region_used;              /* svcGetSystemInfo(0, 1): memory used in the APPLICATION region */
    u32 region_size;              /* osGetMemRegionSize(MEMREGION_APPLICATION) (kernel config page) */
    u32 heap_want, heap_got, linear_want, linear_got;
    Result rc_reslimit, rc_heap_first, rc_linear_first;
    unsigned heap_tries, linear_tries;
} g_start_mem;
void __system_allocateHeaps(void)
{
    Handle rl = 0;
    ResourceLimitType t = RESLIMIT_COMMIT;
    g_start_mem.rc_reslimit = svcGetResourceLimit(&rl, CUR_PROCESS_HANDLE);
    svcGetResourceLimitLimitValues(&g_start_mem.limit, rl, &t, 1);
    svcGetResourceLimitCurrentValues(&g_start_mem.used, rl, &t, 1);
    svcCloseHandle(rl);
    svcGetSystemInfo(&g_start_mem.region_used, 0, 1);
    g_start_mem.region_size = osGetMemRegionSize(MEMREGION_APPLICATION);
    const u32 free = (u32)(g_start_mem.limit - g_start_mem.used) & ~0xFFFu;
    u32 heap = __ctru_heap_size ? __ctru_heap_size : free - __ctru_linear_heap_size;
    if (heap > free) heap = free;
    g_start_mem.heap_want = heap;
    u32 addr = 0;
    for (;;) {
        g_start_mem.heap_tries++;
        const Result rc = svcControlMemory(&addr, 0x08000000, 0, heap, MEMOP_ALLOC, MEMPERM_READ | MEMPERM_WRITE);
        if (R_SUCCEEDED(rc)) break;
        if (!g_start_mem.rc_heap_first) g_start_mem.rc_heap_first = rc;
        if (heap <= (2u << 20)) { heap = 0; addr = 0x08000000; break; }
        heap -= 1u << 20;
    }
    g_start_mem.heap_got = heap;
    u32 linear = __ctru_linear_heap_size ? __ctru_linear_heap_size : (free > heap ? free - heap : 0);
    g_start_mem.linear_want = linear;
    u32 laddr = 0;
    for (;;) {
        g_start_mem.linear_tries++;
        const Result rc = linear ? svcControlMemory(&laddr, 0, 0, linear, MEMOP_ALLOC_LINEAR, MEMPERM_READ | MEMPERM_WRITE) : -1;
        if (linear && R_SUCCEEDED(rc)) break;
        if (!g_start_mem.rc_linear_first) g_start_mem.rc_linear_first = rc;
        if (linear <= (1u << 20)) { linear = 0; laddr = 0; break; }
        linear -= 1u << 20;
    }
    g_start_mem.linear_got = linear;
    __ctru_heap = addr; __ctru_heap_size = heap;
    __ctru_linear_heap = laddr; __ctru_linear_heap_size = linear;
    mappableInit(OS_MAP_AREA_BEGIN, OS_MAP_AREA_END);
    fake_heap_start = (char*)__ctru_heap;
    fake_heap_end = fake_heap_start + heap;
#ifdef WII_FLAT_RAM
    /* the guest RAM is the first 82 MB of the heap block (wii_mem.h), malloc gets what is behind it. With less heap than
     * asked for main() stops with the numbers before anything touches guest RAM. */
    fake_heap_start += heap > WII_RAM_SIZE ? WII_RAM_SIZE : heap;
#endif
}
/* linear heap needed: GPU ~15 MB + modules 11.6 + GX ring 1 + room */
#define LINEAR_MIN_MB 30u
#define LINEAR_MIN_TXT "30"
static void lin_free(void* p) { if (p) linearFree(p); }

static void print_start_mem(FILE* f)
{
    fprintf(f, "%sstart memory: COMMIT limit %.2f MB, used %.2f MB; APPLICATION region %.2f MB, used %.2f MB\n",
            f == stdout ? "3DS: " : "", g_start_mem.limit / 1048576.0, g_start_mem.used / 1048576.0,
            g_start_mem.region_size / 1048576.0, g_start_mem.region_used / 1048576.0);
    fprintf(f, "%sheap %.0f of %.0f MB (%u tries, first error 0x%08lX), linear %.1f of %.1f MB (%u tries, first error 0x%08lX)\n",
            f == stdout ? "3DS: start memory: " : "", g_start_mem.heap_got / 1048576.0, g_start_mem.heap_want / 1048576.0,
            g_start_mem.heap_tries, (unsigned long)g_start_mem.rc_heap_first, g_start_mem.linear_got / 1048576.0,
            g_start_mem.linear_want / 1048576.0, g_start_mem.linear_tries, (unsigned long)g_start_mem.rc_linear_first);
}

#define DIR_ON_SD "sdmc:/nsmbw"
static const char* DEFAULT_ARGS =
    "main.dol --disc disc --rels rels --nand nand --saves saves --timeout 0 "
    "--press A@300-1250/90,DOWN@1700:10,2@1900-6000/120";

static char* g_logbuf;
static u64 g_t0;
static unsigned g_last_count;
static u64 g_last_tick, g_last_big, g_last_probe;
static const WiiHook* g_drawdone;                  /* GXDrawDone HLE: ~2 calls per game frame on the PC */
static unsigned long long g_last_draws, g_last_hw, g_last_tb;
static uint64_t g_prof_last[WII_PROF_N];
static WiiGxStats g_gx_prev;              /* GX phase split since the last split (wii_gx.h) */

static double secs(u64 ticks) { return (double)ticks / SYSCLOCK_ARM11; }

/* malloc'able heap left: free blocks inside newlib's arena + the part of the heap sbrk has not handed out yet */
static double heap_free_mb(void)
{
    extern char* fake_heap_end;
    const struct mallinfo mi = mallinfo();
    return ((double)mi.fordblks + (double)(fake_heap_end - (char*)sbrk(0))) / 1048576.0;
}

static double heap_left_mb(void) { return (double)(fake_heap_end - (char*)sbrk(0)) / 1048576.0; }     /* what malloc never asked for */

static void present(void)
{
    if (gx_citro_active()) { u16 w, h; u8* const fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &w, &h); GSPGPU_FlushDataCache(fb, (u32)w * h * 2); return; }     /* only the console's */
    gfxFlushBuffers();
    if (!gx_citro_active()) gfxSwapBuffers();   /* with citro3d: C3D_FrameEnd swaps the top screen, the console
                                                   (bottom) is single-buffered and only needs the flush */
}

/* FPS counter: rows 0-1 of the bottom screen are their own console window, the log scrolls below (rows 2-29).
 * Once a second (wall clock): FPS = frames shown on the top screen per second (gx_citro_frames_shown),
 * game speed = guest VI retraces per second / 59.94 (100% = the Wii's speed; NSMBW draws one frame per retrace). */
static PrintConsole g_fps_con, g_log_con;
static u64 g_fps_tick;
static unsigned g_fps_frames, g_fps_count;
static int fps_update(unsigned count, u64 now)
{
    if (!g_fps_tick) { g_fps_tick = now; g_fps_frames = gx_citro_frames_shown; g_fps_count = count; return 0; }
    const double dt = secs(now - g_fps_tick);
    if (dt < 1.0) return 0;
    const unsigned shown = gx_citro_frames_shown;
    const double fps = (shown - g_fps_frames) / dt, vis = (count - g_fps_count) / dt;
    g_fps_tick = now; g_fps_frames = shown; g_fps_count = count;
    const int color = fps >= 50 ? 32 : fps >= 25 ? 33 : 31;   /* green / yellow / red */
    consoleSelect(&g_fps_con);
    fprintf(stderr, "\x1b[1;1H\x1b[%d;1mFPS %4.1f\x1b[0m  game speed %3.0f%%     "   /* < 40 columns: */
            "\x1b[2;1HSTART+SELECT = stop    %6.1f s    ", color, fps, 100.0 * vis / 59.94, secs(now - g_t0));
    consoleSelect(&g_log_con);
    return 1;
}

/* Guest-stack sampler (wii_sampler.h): a thread on core 1 (the system core; apps get it through the APT CPU time
 * limit) looks at the guest registers / stack every 1/N s. args.txt "--prof-sample N" (default 500, 0 = off).
 * Report every 600 retraces in log.txt ("guest sampler", top functions by guest address), "hot:" on the bottom. */
static unsigned g_samp_hz = 0;      /* (up to CIA 42 500: since the optimized code keeps lr in a register it only ever names the thread's first function) */
static volatile int g_samp_on;
static int g_samp_core = -1;
static Result g_samp_apt = -1;
static void sampler_main(void* arg)
{
    (void)arg;
    const s64 ns = 1000000000LL / (s64)g_samp_hz;
    while (g_samp_on) { wii_sampler_take(); svcSleepThread(ns); }
}
static void sampler_start(void)
{
    if (!g_samp_hz) return;
    g_samp_apt = APT_SetAppCpuTimeLimit(30);
    g_samp_on = 1;
    static const int cores[] = { 1, 2 };     /* core 2 only if core 1 refuses (shares it with the GX thread) */
    for (int i = 0; i < 2 && g_samp_core < 0; i++)
        if (threadCreate(sampler_main, NULL, 16 * 1024, 0x18, cores[i], true)) g_samp_core = cores[i];
    if (g_samp_core < 0) g_samp_on = 0;
}

/* Start-up test of the GPU vertex transform (gx_variant.h: order, rules, what a stopped GPU leads to). Before CIA 38
 * it drew with every input layout in turn; hardware run 7: the second one stopped the GPU of the 2DS. args.txt
 * --gx-no-bisect: no test; --gx-layout N: layout N, no test; --gx-cpu-xf: CPU transform, no test. */
_Static_assert(GXV_SIG == GX_CITRO_SIG_N, "gx_variant.h signature size");
extern const uint8_t gx_xf_shbin[]; extern const uint32_t gx_xf_shbin_size;
static GxvTest g_gxv;
static char g_gxv_id[48];                /* this build: shader + build time (another build: every way counts again) */
static char g_var_msg[120];
static void log_flush(void);
static int variant_on(void) { return gx_citro_opt_bisect && gx_citro_active(); }
/* log.txt (wii_logfile.h): a fixed size, overwritten in place, written by a thread of its own. LOG_BYTES: about 14 minutes of
 * text; after that the oldest text behind LOG_HEAD goes (tools/log_unwrap.py puts such a file in order) */
#define LOG_BYTES (512u * 1024u)
#define LOG_HEAD (192u * 1024u)
#define LOG_RING (256u * 1024u)
static int g_log_file;                   /* 0: stdout writes the file itself (wii_logfile_open failed) */
static ssize_t logdev_write(struct _reent* r, void* fd, const char* p, size_t n) { (void)r; (void)fd; wii_logfile_put(p, n); return (ssize_t)n; }
static int logdev_open(struct _reent* r, void* f, const char* path, int flags, int mode) { (void)r; (void)f; (void)path; (void)flags; (void)mode; return 0; }
static int logdev_close(struct _reent* r, void* fd) { (void)r; (void)fd; return 0; }
static const devoptab_t g_logdev = { .name = "nslog", .structSize = 4, .open_r = logdev_open, .close_r = logdev_close, .write_r = logdev_write };
static int log_open(void)                /* 0: stdout is the log */
{
    struct stat st;
    if (stat("log.txt", &st) || st.st_size < (off_t)LOG_BYTES)
        fprintf(stderr, "making log.txt (" DIR_ON_SD "), once:\nup to a minute on a full card ...\n");
    present();
    g_log_file = !wii_logfile_open("log.txt", LOG_BYTES, LOG_HEAD, LOG_RING) && AddDevice(&g_logdev) >= 0;
    if (!freopen(g_log_file ? "nslog:" : "log.txt", "w", stdout)) return -1;
    const WiiLogfileStats* s = wii_logfile_stats();
    if (g_log_file) printf("log.txt: %u bytes, the first %u are kept, the rest goes round; made %u bytes longer, ready after %.0f ms\n",
                           (unsigned)s->size, (unsigned)(LOG_HEAD < s->size / 2 ? LOG_HEAD : s->size / 2), (unsigned)s->grown, s->open_ms);
    else printf("log.txt: written directly (no thread / no room)\n");
    return 0;
}
static void log_sync(void);
static void variant_read_log(void)       /* before log.txt is opened for writing: the last run's GXTEST lines */
{
    u32 h = 2166136261u;
    for (u32 i = 0; i < gx_xf_shbin_size; i++) h = (h ^ gx_xf_shbin[i]) * 16777619u;
    snprintf(g_gxv_id, sizeof g_gxv_id, "%08lX %s %s", (unsigned long)h, __DATE__, __TIME__);
    FILE* f = fopen("log.txt", "rb");
    if (!f) return;
    const size_t max = 1u << 20;          /* a log is 100-300 KB; a longer one: its first and its last half MB */
    char* b = malloc(max);
    if (b) {
        size_t n = fread(b, 1, max / 2, f);
        if (n == max / 2) {
            fseek(f, 0, SEEK_END);
            const long len = ftell(f), from = len > (long)max ? len - (long)(max / 2) : (long)(max / 2);
            fseek(f, from, SEEK_SET);
            n += fread(b + n, 1, max / 2, f);
        }
        gxv_parse(b, n, g_gxv_id, g_gxv.skip);
        free(b);
    }
    fclose(f);
}
static void variant_start(void)          /* log.txt is open */
{
    printf("GXTEST id %s\n", g_gxv_id);
    for (int k = 0; k < GXV_N; k++)
        if (g_gxv.skip[k]) {
            printf("GXTEST hang %s\n", gxv_ways[k].id);
            printf("3DS: GX test: %s left out, the GPU stopped with it in an earlier run\n", gxv_ways[k].what);
            fprintf(stderr, "GX way %s left out (GPU stopped)\n", gxv_ways[k].id);
        }
    if (variant_on()) wii_gx_opt_xf = gx_citro_opt_stream = 0;       /* the CPU transform and whole frames until the test */
}
static void variant_test(unsigned count)
{
    if (!variant_on() || g_gxv.state == GXV_DONE) return;
    static uint8_t sig[GX_CITRO_SIG_N];
    int content = -1;
    const int have = g_gxv.state != GXV_IDLE && gx_citro_probe_result(g_gxv.from + GXV_SETTLE, &content, sig);
    const int r = gxv_step(&g_gxv, count, have, content, sig, gx_citro_gpu_stuck());
    if (r & GXV_PROBE) gx_citro_probe(count);
    if (r & GXV_RESULT) {
        static const char* const word[] = {"", "ok", "no", "no", "hang", ""};
        static const char* const text[] = {"", "draws the reference picture", "does NOT draw the reference picture", "no picture taken in time", "the GPU STOPPED", ""};
        const int k = g_gxv.last, e = g_gxv.result[k];
        printf("GXTEST %s %s\n", word[e], gxv_ways[k].id);
        printf("3DS: retrace %u, GX test: %s: %s (block difference to the CPU transform %.2f, largest %d, content %d, reference %d)\n", count,
               gxv_ways[k].what, text[e], g_gxv.diff[k], g_gxv.dmax[k], g_gxv.content[k], g_gxv.ref_content);
    }
    if (r & GXV_SWITCH) {
        const int k = g_gxv.way;
        if (k >= 0) {
            gx_citro_opt_layout = gxv_ways[k].layout; gx_citro_opt_direct = gxv_ways[k].direct; gx_citro_opt_fold = gxv_ways[k].fold;
            gx_citro_opt_stream = !gxv_ways[k].stream ? 0 : g_gxv.state == GXV_TRY ? 2 : 1;      /* the test screen has few draws: small parts */
        }
        wii_gx_opt_xf = k >= 0;
        if (g_gxv.state == GXV_TRY) {
            printf("GXTEST try %s\n3DS: retrace %u, GX test: %s\n", gxv_ways[k].id, count, gxv_ways[k].what);
            log_sync();                   /* on the card before the GPU gets it */
        }
    }
    if (r & GXV_END) {
        const char* what = g_gxv.way >= 0 ? gxv_ways[g_gxv.way].what : "CPU transform (slower)";
        printf("3DS: retrace %u, GX test over: %s%s\n", count, what,
               g_gxv.way < 0 && !g_gxv.ref_ok && !gx_citro_gpu_stuck() ? ", no reference picture to compare with" : "");
        snprintf(g_var_msg, sizeof g_var_msg, "GX: %s\n", g_gxv.way >= 0 ? gxv_ways[g_gxv.way].what : "CPU transform (slower)");
        log_sync();
    }
}
/* Any time in the run: the GPU stopped. Once into the log (the next start leaves this way out), on the bottom screen
 * with every heartbeat. */
static void gpu_stuck_report(unsigned count, int beat)
{
    static int told;
    if (!gx_citro_active() || !gx_citro_gpu_stuck()) return;
    if (!told) {
        told = 1;
        const int k = g_gxv.way;
        if (variant_on() && g_gxv.state == GXV_DONE && k >= 0) printf("GXTEST hang %s\n", gxv_ways[k].id);
        const GxCitroStats* g = gx_citro_stats();
        printf("3DS: retrace %u, THE GPU STOPPED (a frame not finished after 1.5 s): no picture from here on. GPU transform %d, layout %d, "
               "written directly %d; frames drawn %llu, GPU transform draws %llu (%llu direct)\n", count, wii_gx_opt_xf, gx_citro_opt_layout,
               gx_citro_opt_direct, (unsigned long long)g->frames_drawn, (unsigned long long)g->xf_draws, (unsigned long long)g->direct_draws);
        log_sync();
    }
    if (beat) fprintf(stderr, "\n*** THE GPU STOPPED: no picture ***\nTake a photo of this screen.\nPress START+SELECT, then start the\ngame again: it uses the next way.\n\n");
}

/* New 3DS CPU mode (hardware run 6, 2026-12-14: the same scene ran 2.5 and 9.4 vi/s; wauwau: switching 804 MHz / L2
 * on in Rosalina made the game SLOWER). PTMSYSM_ConfigureNew3DSCPU: bit 0 = 804 MHz, bit 1 = L2 cache (ptm:sysm, in
 * nsmbw.rsf). Nothing is assumed: on the title screen (retraces CPU_T0.., steady, heavy) the 4 modes take turns in
 * slices of CPU_SLICE retraces, CPU_ROUNDS rounds (every 2nd round backwards), the first CPU_SKIP retraces of a slice
 * are not counted; the mode with the lowest median time per retrace stays (hw_pick.h). What each mode really gives:
 * "loop" = a fixed ARM loop (clock), "256 KB" = cache lines read per us from a block larger than L1 (L2 cache); both
 * timed by the system tick (268.1 MHz, constant; Azahar: same in all modes).
 * args.txt --cpu-mode N (0-3): no test, that mode; --cpu-mode -1: no test, untouched. */
static double loop_rate_n(u32 n)       /* million loop iterations per second */
{
    const double want = n;
    const u64 t0 = svcGetSystemTick();
    __asm__ volatile("1: subs %0, %0, #1\n\tbne 1b" : "+r"(n) : : "cc");
    const u64 dt = svcGetSystemTick() - t0;
    return dt ? want / ((double)dt / SYSCLOCK_ARM11) / 1e6 : 0.0;
}
static double loop_rate(void) { return loop_rate_n(2000000); }
static double mem_rate_n(int passes)   /* 32-byte lines read per us from 256 KB, after one warm-up pass */
{
    static const volatile u32* p;
    if (!p) p = (const volatile u32*)calloc(1, 256 * 1024);
    if (!p) return 0.0;
    u64 t0 = 0;
    for (int pass = 0; pass <= passes; pass++) {
        if (pass == 1) t0 = svcGetSystemTick();
        for (u32 i = 0; i < 256 * 1024 / 4; i += 8) (void)p[i];
    }
    const u64 dt = svcGetSystemTick() - t0;
    return dt ? passes * 8192.0 / ((double)dt / SYSCLOCK_ARM11) / 1e6 : 0.0;
}
static double mem_rate(void) { return mem_rate_n(4); }
static double g_loop_start;
static int g_cpu_arg = -2;             /* --cpu-mode: -2 = test (default), -1 = untouched, 0..3 = fixed */
static const char* const g_cpu_name[HW_MODES] = { "268 MHz", "804 MHz", "268 MHz + L2", "804 MHz + L2" };
static int cpu_set(int v)
{
    Result r = ptmSysmInit();
    if (R_SUCCEEDED(r)) { r = PTMSYSM_ConfigureNew3DSCPU((u8)v); ptmSysmExit(); }
    return R_SUCCEEDED(r) ? 0 : (int)r;
}
#define CPU_T0 640u                     /* title screen: loaded at ~626, left by the scripted A presses at ~916 (run 6) */
#define CPU_SLICE 8u
#define CPU_SKIP 2u
#define CPU_ROUNDS 5u
#define CPU_N (CPU_ROUNDS * (CPU_SLICE - CPU_SKIP))
static double g_cpu_ms[HW_MODES][CPU_N];
static int g_cpu_n[HW_MODES], g_cpu_err[HW_MODES], g_cpu_pick = -1;
static char g_cpu_msg[120];
/* Once a second after the test: is it still the mode the launcher set (hw_pick.h hw_mode_lost)? */
static double g_cpu_loop0, g_cpu_mem0; static unsigned g_cpu_lost;
static void cpu_quick(double* loop, double* mem)       /* the best of three: an interrupt must not count */
{
    *loop = *mem = 0;
    for (int i = 0; i < 3; i++) { const double l = loop_rate_n(30000); if (l > *loop) *loop = l; }
    *mem = mem_rate_n(1);
}
static void cpu_watch(unsigned count, int mem)         /* on the report thread, which others interrupt: only a slow second look counts */
{
    if (g_cpu_arg != -2 || g_cpu_pick < 0 || g_cpu_err[g_cpu_pick]) return;
    static int slow;
    double l = 0, m = 0;
    if (!(g_cpu_loop0 > 0)) { cpu_quick(&g_cpu_loop0, &g_cpu_mem0); return; }
    if (mem || slow) cpu_quick(&l, &m);                /* 256 KB: every 10 s is enough */
    else { for (int i = 0; i < 3; i++) { const double x = loop_rate_n(30000); if (x > l) l = x; } m = g_cpu_mem0; }
    if (!hw_mode_lost(l, m, g_cpu_loop0, g_cpu_mem0)) { slow = 0; return; }
    if (slow++ < 2) return;                            /* three seconds in a row: not just a busy moment */
    slow = 0;
    const int e = cpu_set(g_cpu_pick);
    double l1, m1;
    cpu_quick(&l1, &m1);
    if (g_cpu_lost++ < 50)
        printf("3DS: retrace %u, the CPU mode was changed from outside (Rosalina menu?): loop %.0f M/s, 256 KB %.1f lines/us; %s set again: %s, %.0f M/s, %.1f lines/us\n",
               count, l, m, g_cpu_name[g_cpu_pick], e ? "FAILED" : "ok", l1, m1);
    snprintf(g_cpu_msg, sizeof g_cpu_msg, "CPU was slowed down (Rosalina?):\n%s set again\n", g_cpu_name[g_cpu_pick]);
}
static void cpu_test(unsigned count, u64 now)
{
    static u64 prev;
    const double ms = secs(now - prev) * 1000.0;       /* the retrace that just ended */
    prev = now;
    if (g_cpu_arg != -2 || g_cpu_pick >= 0 || count < CPU_T0) return;
    const unsigned rel = count - CPU_T0, slice = rel / CPU_SLICE, pos = rel % CPU_SLICE;
    if (slice >= HW_MODES * CPU_ROUNDS) {
        double med[HW_MODES]; int ok[HW_MODES];
        for (int m = 0; m < HW_MODES; m++) { ok[m] = !g_cpu_err[m] && g_cpu_n[m] > 0; med[m] = hw_median(g_cpu_ms[m], g_cpu_n[m]); }
        const int best = hw_pick_mode(med, ok);
        g_cpu_pick = best < 0 ? 0 : best;
        if (best >= 0) cpu_set(best);
        printf("3DS: retrace %u, CPU mode test (median ms per retrace, fastest retrace, error):", count);
        for (int m = 0; m < HW_MODES; m++)
            printf(" %s %.1f (%.1f, 0x%08X)%s", g_cpu_name[m], med[m], g_cpu_n[m] ? g_cpu_ms[m][0] : 0.0, (unsigned)g_cpu_err[m], m < 3 ? "," : "");
        printf(" -> %s\n", best >= 0 ? g_cpu_name[best] : "untouched (no mode could be set)");
        snprintf(g_cpu_msg, sizeof g_cpu_msg, "CPU ms: 268 %.0f, 804 %.0f,\n268+L2 %.0f, 804+L2 %.0f -> %s\n", med[0], med[1], med[2], med[3],
                 best >= 0 ? g_cpu_name[best] : "untouched");
        return;
    }
    const unsigned round = slice / HW_MODES, k = slice % HW_MODES;
    const int m = (int)(round & 1 ? HW_MODES - 1 - k : k);
    if (pos == 0) {
        const int e = cpu_set(m);
        if (e) g_cpu_err[m] = e;
        if (round == 0) {
            const double l = loop_rate(), c = mem_rate();
            printf("3DS: retrace %u, CPU mode %s: set %s, loop %.0f M/s, 256 KB %.1f lines/us\n", count, g_cpu_name[m], e ? "FAILED" : "ok", l, c);
        }
    }
    if (pos >= CPU_SKIP && g_cpu_n[m] < (int)CPU_N) g_cpu_ms[m][g_cpu_n[m]++] = ms;
}

/* 3DS buttons (pad_map.h): polled every 4 ms on core 1, so a short tap is not lost while the game runs at 10 fps.
 * The launcher's retrace HLE takes them (wii_input_script.h, live buttons); the first press ends the input script. */
_Static_assert((u32)PAD_A == (u32)KEY_A && (u32)PAD_B == (u32)KEY_B && (u32)PAD_X == (u32)KEY_X && (u32)PAD_Y == (u32)KEY_Y &&
               (u32)PAD_L == (u32)KEY_L && (u32)PAD_R == (u32)KEY_R && (u32)PAD_ZL == (u32)KEY_ZL && (u32)PAD_ZR == (u32)KEY_ZR &&
               (u32)PAD_START == (u32)KEY_START && (u32)PAD_SELECT == (u32)KEY_SELECT, "pad_map.h buttons");
_Static_assert((u32)PAD_DRIGHT == (u32)KEY_DRIGHT && (u32)PAD_DLEFT == (u32)KEY_DLEFT && (u32)PAD_DUP == (u32)KEY_DUP && (u32)PAD_DDOWN == (u32)KEY_DDOWN &&
               (u32)PAD_CRIGHT == (u32)KEY_CPAD_RIGHT && (u32)PAD_CLEFT == (u32)KEY_CPAD_LEFT && (u32)PAD_CUP == (u32)KEY_CPAD_UP &&
               (u32)PAD_CDOWN == (u32)KEY_CPAD_DOWN, "pad_map.h directions");
static volatile u32 g_pad_raw;
static volatile int g_pad_run, g_pad_quit;
static int g_pad_core = -1;
/* platforms that tip with the remote (1-2) follow the console (pad_tilt.h). args.txt: --no-tilt (then the script's TILTR / TILTL work), --tilt-flip */
static int g_tilt_on = 1, g_tilt_flip;
static volatile s16 g_tilt_raw[3];
static volatile float g_tilt;
extern unsigned long long nsmbw_coins_drawn, nsmbw_coins_kept, nsmbw_pairs_hit;
extern int nsmbw_opt_drawskip;           /* nsmbw_hle.cpp: 1 = the game leaves out drawing a picture when it is late (wii_drawskip.h) */
static void tilt_poll(void)
{
    static float s;
    accelVector v;
    hidAccelRead(&v);
    g_tilt_raw[0] = v.x; g_tilt_raw[1] = v.y; g_tilt_raw[2] = v.z;
    tilt_step(&s, v.x, v.y, v.z);
    g_tilt = g_tilt_flip ? -s : s;
    wii_input_tilt_set(g_tilt);
}
static volatile int g_measure_want;       /* cpu_count.h, then gx_probe.h */
static void pad_poll(void)
{
    static unsigned touched;             /* polls the finger has been on the lower screen */
    hidScanInput();
    const u32 k = hidKeysHeld();
    touched = k & KEY_TOUCH ? touched + 1 : 0;
    if (touched == 200) g_measure_want = 1;       /* 0.8 s */
    g_pad_raw = k;
    if (pad_quit(k)) g_pad_quit = 1;
    wii_input_live_set(pad_to_wii(k));
    if (g_tilt_on) tilt_poll();
}
static void pad_main(void* arg)
{
    (void)arg;
    while (g_pad_run) { pad_poll(); svcSleepThread(4 * 1000 * 1000); }
}
static void pad_start(void)
{
    static const int cores[] = { 1, 2 };
    g_pad_run = 1;
    for (int i = 0; i < 2 && g_pad_core < 0; i++)
        if (threadCreate(pad_main, NULL, 8 * 1024, 0x18, cores[i], true)) g_pad_core = cores[i];
}
static u32 pad_held(void)              /* the poll thread owns hidScanInput while it runs */
{
    if (g_pad_core >= 0) return g_pad_raw;
    hidScanInput();
    return hidKeysHeld();
}

/* The log so far to its thread (wii_logfile.h: at most a second later it is on the SD card); timed: the game stands still here.
 * Hardware run 8: 4.4 - 7.0 s six times, when the file grew into a new cluster of the card. */
static double g_flush_max, g_flush_sum; static unsigned g_flush_n;
static u64 g_flush_last;
static void log_flush(void)
{
    const u64 t0 = svcGetSystemTick();
    fflush(stdout);
    g_flush_last = svcGetSystemTick();
    const double ms = secs(g_flush_last - t0) * 1000.0;
    g_flush_sum += ms; g_flush_n++;
    if (ms > g_flush_max) g_flush_max = ms;
}
static void log_sync(void) { log_flush(); if (g_log_file) wii_logfile_sync(3000); }     /* ... and wait until it is there */

static WiiGxThreadStats g_gxt_last;
static uint64_t g_disc_t;
static volatile unsigned g_rep_count;    /* the retrace now */
static int g_rep_lines;                  /* the console has new text */
#include "frame_log.h"
#include "cpu_count.h"
/* the counters belong to the core that asks: only from the game's thread */
extern void (*nsmbw_idle_hook)(int begins);
static CpuCount g_cpu_count;
static u64 pmu(PerfCounterOperation op, u32 a, u64 b, int* bad) { u64 v = 0; const Result r = svcControlPerformanceCounter(&v, op, a, b); if (bad && R_FAILED(r)) *bad = 1; return v; }
static int pmu_open(void) { int bad = 0; pmu(PERFCOUNTEROP_ENABLE, 0, 0, &bad); return bad; }
static void pmu_close(void) { nsmbw_idle_hook = NULL; pmu(PERFCOUNTEROP_DISABLE, 0, 0, NULL); }
static void pmu_events(unsigned a, unsigned b)
{
    pmu(PERFCOUNTEROP_SET_EVENT, PERFCOUNTERREG_CORE_COUNT_REG_0, a, NULL); pmu(PERFCOUNTEROP_SET_EVENT, PERFCOUNTERREG_CORE_COUNT_REG_1, b, NULL);
    pmu(PERFCOUNTEROP_SET_EVENT, PERFCOUNTERREG_CORE_CYCLE_COUNTER, PERFCOUNTEREVT_CORE_CYCLE_COUNT, NULL);
}
static void pmu_read(uint32_t v[3]) { for (u32 k = 0; k < 3; k++) v[k] = (uint32_t)pmu(PERFCOUNTEROP_GET_VALUE, PERFCOUNTERREG_CORE_COUNT_REG_0 + k, 0, NULL); }
static const CpuCountIo g_pmu = { pmu_open, pmu_close, pmu_events, pmu_read };
static void cpu_idle(int begins) { if (begins) cc_sleep(&g_cpu_count, &g_pmu); else cc_wake(&g_cpu_count, &g_pmu); }
static void cpu_count(void)            /* once a retrace */
{
    if (!g_cpu_count.on && !g_cpu_count.want) return;
    if (!g_cpu_count.on) nsmbw_idle_hook = cpu_idle;
    const int r = cc_retrace(&g_cpu_count, &g_pmu);
    if (!r) return;
    nsmbw_idle_hook = NULL;
    if (r > 0) cc_print(&g_cpu_count, stdout); else printf("3DS: the CPU's counters cannot be read here\n");
    gx_citro_measure();                               /* the GPU's turn */
}
#include "report.h"

/* the frame that has just ended, for the list of the longest */
static FrameLog g_frames;
static void frame_note(unsigned count, u64 now)
{
    static u64 last; static WiiGxThreadStats t0; static uint64_t tex, runs, rt, left, begin, texms, drains, draws, verts, hits, copies, baked, redone;
    const WiiGxThreadStats t = *wii_gxthread_stats();
    const WiiGxStats* g = wii_gx_stats();
    const GxCitroStats* c = gx_citro_stats();
    const double k = 1000.0 / SYSCLOCK_ARM11;
    if (last) {
        const FrameRec r = {.count = count, .ms = (float)((double)(now - last) * k), .logic = (float)((double)(t.fr_lead + t.fr_body - t0.fr_lead - t0.fr_body) * k), .wait = (float)((double)(t.fr_wait - t0.fr_wait) * k),
                            .copy = (float)((double)(t.fr_begin - t0.fr_begin) * k), .gx = (float)((double)(t.busy_ticks - t0.busy_ticks) * k), .disc = (float)((double)(wii_prof_ticks[WII_PROF_DVD] - g_disc_t) * k),
                            .begin = (float)((double)(c->begin_ticks - begin) * k), .texms = (float)((double)(g->prof_raw[WII_GX_PROF_TEXTURE] - texms) * k), .drains = (uint32_t)(c->drains - drains), .draws = (uint32_t)(g->draws - draws), .verts = (uint32_t)(g->verts - verts), .fresh = (uint32_t)((g->verts - verts) - (g->vc_hit_verts - hits)),
                            .copies = (uint32_t)(c->efb_copies - copies), .baked = (uint32_t)(g->ind_baked - baked), .redone = (uint32_t)(g->redone - redone),
                            .tex = (uint32_t)(g->tex_decoded - tex), .runs = (uint32_t)(g->vc_fills - runs), .targets = (uint32_t)(c->rt_created - rt), .left = (uint32_t)(c->frames_skipped - left)};
        frame_log_add(&g_frames, &r);
    }
    last = now; t0 = t; begin = c->begin_ticks; texms = g->prof_raw[WII_GX_PROF_TEXTURE]; drains = c->drains; draws = g->draws; verts = g->verts; hits = g->vc_hit_verts; copies = c->efb_copies; baked = g->ind_baked; redone = g->redone; tex = g->tex_decoded; runs = g->vc_fills; rt = c->rt_created; left = c->frames_skipped; g_disc_t = wii_prof_ticks[WII_PROF_DVD];
}

/* every guest VI retrace, on the running guest fiber: nothing here may take long (report.h) */
static void heartbeat(unsigned count)
{
    /* a report every 60 retraces, or every 10 s when the game is slow (run 14: at 1.6 VI/s on the world map the 600-retrace
       lines and the log flush came every 6 minutes, so nothing of that scene reached the SD card) */
    static u64 beat_t, big_t;
    const u64 now = svcGetSystemTick();
    if (!beat_t) beat_t = big_t = now;
    const int beat = count % 60 == 0 || secs(now - beat_t) >= 10.0;
    const int big = count % 600 == 0 || (beat && secs(now - big_t) >= 60.0);
    g_rep_count = count;
    if (count == gx_citro_opt_measure_at && count) g_measure_want = 1;
    if (g_measure_want) { g_measure_want = 0; if (!g_cpu_count.on) g_cpu_count.want = 1; }
    cpu_count();
    { const u32 ns = gx_citro_active() ? gx_citro_vi_ns() : 0; wii_irq_vi.period_ns = ns ? ns : WII_VI_PERIOD_NS; }     /* the screen's clock (gx_show.h) */
    if (gx_citro_active()) frame_note(count, now);
    static int live_on;                               /* 3DS buttons count once the strap-screen test is over */
    if (!live_on && (!variant_on() || g_gxv.state == GXV_DONE)) { live_on = 1; wii_input_live_enable(1); }
    variant_test(count);
    gpu_stuck_report(count, beat);
    cpu_test(count, now);
    if (beat) {
        beat_t = now;
        log_flush();                      /* this thread's own lines, a copy in memory; a crash loses at most ~2 s of log */
        if (g_rep_busy) g_rep_missed++;
        else {
            wii_prof_flush();
            g_ask.count = count; g_ask.now = now; g_ask.big = big; g_ask.beat = 1; g_ask.frames = NULL;
            memcpy(g_ask.prof, wii_prof_ticks, sizeof g_ask.prof);
            if (big) { big_t = now; g_ask.frames = frame_log_turn(&g_frames); }
            __sync_synchronize();
            g_rep_busy = 1;
            if (g_rep_core >= 0) LightEvent_Signal(&g_rep_wake);
            else { report(&g_ask); g_rep_busy = 0; fps_update(count, now); fflush(stderr); present(); }
        }
        /* the top screen read back: only for the tests that need its picture (it costs a frame: hardware run 10) */
        if (gx_citro_opt_probe_save && (count % gx_citro_opt_probe_every == 0 || secs(now - g_last_probe) >= 30.0) && gx_citro_active() &&
            !(variant_on() && count >= GXV_FIRST && g_gxv.state != GXV_DONE)) {   /* printed at the next frame begin */
            gx_citro_probe(count);
            g_last_probe = now;
        }
        if (count % 600 == 0 && gx_citro_opt_ab) {   /* A/B test of draw merging (gx_citro.h) */
            gx_citro_opt_merge = (count / 600) % 2 == 0;
            printf("3DS: retrace %u, GX draw merging %s (A/B test)\n", count, gx_citro_opt_merge ? "ON" : "OFF");
        }
    }
    if (g_pad_core < 0) pad_poll();                    /* no poll thread: once per retrace */
    if (g_pad_quit) wii_launcher_stop(17, "START + SELECT pressed (3DS)");
}

/* after every stop (summary already printed); may run on any guest fiber's thread */
static void stop_and_wait(int code)
{
    g_samp_on = 0;
    report_stop();
    snd_stop();
    if (g_gxv.state == GXV_TRY && !gx_citro_gpu_stuck()) printf("GXTEST quit\n");   /* not the GPU's fault */
    log_sync();
    fprintf(stderr, "\nstopped: exit %d after %.0f s\nlog: " DIR_ON_SD "/log.txt\npress START to quit\n",
            code, secs(svcGetSystemTick() - g_t0));
    present();
    while (pad_held() & KEY_START) svcSleepThread(20 * 1000 * 1000);    /* still held from START + SELECT */
    while (!(pad_held() & KEY_START)) svcSleepThread(20 * 1000 * 1000);
    g_pad_run = 0;                                     /* the poll thread must be gone before hidExit in exit() */
    if (g_pad_core >= 0) svcSleepThread(50 * 1000 * 1000);
    if (g_tilt_on) HIDUSER_DisableAccelerometer();
    /* Clean shutdown (first New 2DS XL quit crashed, 2026-12-14; Azahar never minded): stop the GX thread on
       core 2 (unless this IS that thread: then the game blocks in its next GXDrawDone), end citro3d, then the
       framebuffers / GSP (gfxExit) before libctru frees the linear heap in exit(). */
    if (wii_gxthread_running() && !wii_gxthread_is_current()) wii_gxthread_stop();
    if (g_log_file) { fflush(stdout); wii_logfile_close(); }
    gx_citro_exit();
    gfxExit();
    exit(code);
}

/* The game folder (2026-12-14: hardware runs 3 + 4 stopped with "no sdmc:/nsmbw folder" after wauwau copied it).
 * Tries the usual places a copy ends up (case, an extra level from copying a folder into a folder of the same name,
 * the 3ds folder); the folder must hold main.dol. If none: says what IS in the SD root and in any nsmbw-like folder,
 * on the bottom screen (no log possible without the folder). */
static int has_main_dol(void) { FILE* f = fopen("main.dol", "rb"); if (f) fclose(f); return f != NULL; }
static void list_dir(const char* path)
{
    DIR* d = opendir(path);
    if (!d) { fprintf(stderr, "  %s: cannot open\n", path); return; }
    fprintf(stderr, "  %s contains:", path);
    int n = 0;
    for (struct dirent* e; (e = readdir(d)) && n < 24; n++)
        fprintf(stderr, " %s%s", e->d_name, e->d_type == DT_DIR ? "/" : "");
    fprintf(stderr, n ? "\n" : " (nothing)\n");
    closedir(d);
}
static int g_inside;                    /* the game's files are in the CIA (inside.h) */
static int find_game_dir(void)
{
    FILE* in = romfsInit() == 0 ? fopen(INSIDE_ROOT "main.dol", "rb") : NULL;
    if (in) {
        fclose(in); g_inside = 1;
        mkdir(DIR_ON_SD, 0777);          /* saves and log; there already except on a new console */
        if (chdir(DIR_ON_SD) == 0) { fprintf(stderr, "game files: in this CIA\n"); return 1; }
        fprintf(stderr, "cannot make the folder " DIR_ON_SD "\n(SD card missing, full or locked?)\n");
        return 0;
    }
    static const char* const cands[] = { DIR_ON_SD, "sdmc:/NSMBW", "sdmc:/Nsmbw", "sdmc:/nsmbw/nsmbw", "sdmc:/3ds/nsmbw",
                                         "sdmc:/sdmc/nsmbw", "sdmc:/nsmbw/sdmc/nsmbw" };
    for (unsigned i = 0; i < sizeof cands / sizeof *cands; i++)
        if (chdir(cands[i]) == 0 && has_main_dol()) {
            if (i) fprintf(stderr, "game folder: %s (not " DIR_ON_SD ")\n", cands[i]);
            return 1;
        }
    fprintf(stderr, "no game folder with main.dol found.\nNeeded: SD:/nsmbw/main.dol, disc/, rels/, nand/\n");
    list_dir("sdmc:/");
    for (unsigned i = 0; i < sizeof cands / sizeof *cands; i++) {
        DIR* d = opendir(cands[i]);
        if (d) { closedir(d); list_dir(cands[i]); }
    }
    fprintf(stderr, "Take a photo of this screen.\n");
    return 0;
}

/* The recompiled game reads and writes 2 and 4 bytes at addresses that are no multiple of that (wii_fast.h, test_arm_codegen.sh):
 * the ARM11 can do it only if the system switched it on. Checked here so that a log from the real console proves it. */
static int unaligned_check(void)
{
    static uint8_t b[16] __attribute__((aligned(8)));
    int bad = 0;
    for (int i = 0; i < 16; i++) b[i] = (uint8_t)(0x11 * i);
    for (uint32_t o = 1; o < 8; o++) {
        uint32_t v, h, e = 0; uint8_t* p = b + o;
        __asm__ volatile("ldr %0, [%2]\n\tldrh %1, [%2]" : "=&r"(v), "=&r"(h) : "r"(p) : "memory");
        for (int k = 3; k >= 0; k--) e = e << 8 | p[k];
        bad += v != e || h != (e & 0xFFFFu);
        v = 0xA1B2C3D4u; h = 0x5E6Fu;
        __asm__ volatile("str %0, [%2]\n\tstrh %1, [%2, #4]" : : "r"(v), "r"(h), "r"(p) : "memory");
        bad += p[0] != 0xD4 || p[1] != 0xC3 || p[2] != 0xB2 || p[3] != 0xA1 || p[4] != 0x6F || p[5] != 0x5E || (o > 1 && b[o - 1] != (uint8_t)(0x11 * (o - 1)));
        for (int i = 0; i < 16; i++) b[i] = (uint8_t)(0x11 * i);
    }
    return bad;
}

static int g_no_sound;                  /* args.txt --no-sound */
static void sound_start(void)
{
    const int r = g_no_sound ? -1 : snd_start();
    if (r == SND_OK) wii_irq_ai_want = wii_audio_want;         /* AI interrupts follow the sound device from here on */
    else wii_ax_mix_on = 0;
    static const char* const why[] = { "on", "OFF: SD:/3ds/dspfirm.cdc is missing", "OFF: ndspInit failed" };
    printf("3DS: sound: %s (ndspInit 0x%08lX, %s)\n", r < 0 ? "off (--no-sound)" : why[r], (unsigned long)snd_result,
           snd_emulator() ? "emulator" : "real console");
    printf("3DS: system info 0x20000: 0x%08lX value %lu, 0x10000: 0x%08lX value 0x%lX\n", (unsigned long)snd_emu_info[0], (unsigned long)snd_emu_info[1],
           (unsigned long)snd_emu_info[2], (unsigned long)snd_emu_info[3]);
    const int un = unaligned_check();
    printf("3DS: memory accesses at odd addresses: %s (%d of 14 checks wrong)\n", un ? "WRONG" : "right", un);
    { unsigned n = 0; const unsigned b = wii_words_check(&n); printf("3DS: word blocks (ldm / stm): %s (%u of %u checks wrong)\n", b ? "WRONG" : "right", b, n); }
    if (r > 0) fprintf(stderr, "no sound: %s\n", r == SND_NO_FIRM ? "SD:/3ds/dspfirm.cdc missing.\nRosalina menu (L+Down+Select), Misc.\noptions, Dump DSP firmware makes it" : why[r]);
}

static int split_args(char* s, char** argv, int max)
{
    int n = 0;
    for (char* t = strtok(s, " \t\r\n"); t && n < max; t = strtok(NULL, " \t\r\n")) argv[n++] = t;
    return n;
}

int main(void)
{
    gfxInitDefault();
    g_loop_start = loop_rate();           /* the clock the system started us with (exheader 804 MHz / L2 flags) */
    consoleInit(GFX_BOTTOM, &g_fps_con);
    consoleSetWindow(&g_fps_con, 0, 0, 40, 2);
    consoleInit(GFX_BOTTOM, &g_log_con);   /* selected: stderr goes here */
    consoleSetWindow(&g_log_con, 0, 2, 40, 28);
    fprintf(stderr, "NSMBW recomp, 3DS launcher\n");
    print_start_mem(stderr);
    fprintf(stderr, "CPU loop at start %.0f M/s\n", g_loop_start);
    present();
    const int gx = gx_citro_init();
    if (gx) fprintf(stderr, "GX: citro3d setup failed (step %d): no picture\n", -gx);
    fprintf(stderr, "heap %.1f MB, linear %.1f MB (%.1f MB free)\n", __ctru_heap_size / 1048576.0,
            __ctru_linear_heap_size / 1048576.0, linearSpaceFree() / 1048576.0);
    present();

    if (!find_game_dir()) stop_and_wait(1);
    static char argbuf[4096];
    FILE* af = fopen("args.txt", "r");
    if (af) {
        const size_t n = fread(argbuf, 1, sizeof argbuf - 1, af);
        argbuf[n] = 0;
        fclose(af);
    } else {
        strcpy(argbuf, DEFAULT_ARGS);
    }
    fprintf(stderr, "args (%s): %s\n", af ? "args.txt" : "default", argbuf);
    static char* argv[64];
    static char* all[64];
    argv[0] = "nsmbw";
    const int nall = split_args(argbuf, all, 62);
    static char in_cia[4][32];
    int argc = 1, nin = 0;
    nsmbw_opt_drawskip = 1;                /* (--drawskip 0: as up to CIA 43) */
    for (int i = 0; i < nall; i++) {       /* "--gx-..." switches are gx_citro.c's (see gx_citro.h) */
        if (!strcmp(all[i], "--prof-sample") && i + 1 < nall) { g_samp_hz = (unsigned)strtoul(all[++i], NULL, 0); continue; }
        if (!strcmp(all[i], "--cpu-mode") && i + 1 < nall) { g_cpu_arg = atoi(all[++i]); continue; }   /* see cpu_test */
        const int used = gx_citro_option(all[i], i + 1 < nall ? all[i + 1] : NULL);
        if (used) { i += used - 1; continue; }
        if (!strcmp(all[i], "--no-tilt")) { g_tilt_on = 0; continue; }
        if (!strcmp(all[i], "--tilt-flip")) { g_tilt_flip = 1; continue; }
        if (!strcmp(all[i], "--no-sound")) g_no_sound = 1;       /* and on to the launcher: nothing is mixed either */
        argv[argc] = all[i];
        if (g_inside && nin < 4 && (argv[argc] = inside_arg(i ? all[i - 1] : NULL, all[i], in_cia[nin])) != all[i]) nin++;
        argc++;
    }
    if (gx_citro_active() && !gx_citro_screen()) fprintf(stderr, "GX: no memory for the top screen: no picture\n");
    if (gx_citro_opt_budget_mb) wii_launcher_gx_tex_budget = (unsigned long)gx_citro_opt_budget_mb << 20;

    variant_read_log();
    if (log_open()) {
        fprintf(stderr, "cannot write " DIR_ON_SD "/log.txt\n");
        stop_and_wait(1);
    }
    print_start_mem(stdout);
    printf("3DS: game files: %s\n", g_inside ? "in the CIA" : "on the SD card");
    printf("3DS: CPU loop at start: %.0f M/s (the mode the system started the app in; Azahar at 100%%: one instruction "
           "per 268 MHz tick)\n", g_loop_start);
    if (g_cpu_arg >= 0 && g_cpu_arg <= 3) {   /* args.txt --cpu-mode N: that mode for the whole run, no test */
        const int e = cpu_set(g_cpu_arg);
        printf("3DS: CPU mode %s (--cpu-mode %d): %s, loop %.0f M/s\n", g_cpu_name[g_cpu_arg], g_cpu_arg, e ? "FAILED" : "set", loop_rate());
        fprintf(stderr, "CPU mode %s %s\n", g_cpu_name[g_cpu_arg], e ? "FAILED" : "set");
    }
    if (g_start_mem.heap_got < g_start_mem.heap_want || g_start_mem.linear_got < (LINEAR_MIN_MB << 20)) {
        fprintf(stderr, "NOT ENOUGH MEMORY for the game: heap %.0f of %.0f MB, linear %.1f MB (" LINEAR_MIN_TXT " needed).\n"
                "Take a photo of this screen.\n", g_start_mem.heap_got / 1048576.0, g_start_mem.heap_want / 1048576.0,
                g_start_mem.linear_got / 1048576.0);
        printf("3DS: NOT ENOUGH MEMORY: stopped before the game\n");
        log_sync();
        stop_and_wait(3);
    }
    wii_modules_alloc = linearAlloc;           /* big runtime buffers in the linear heap (see __ctru_heap_size) */
    wii_modules_free = lin_free;
    wii_gxthread_alloc = linearAlloc;
    wii_gxthread_free = lin_free;
    g_logbuf = malloc(g_log_file ? 16 * 1024 : 256 * 1024);
    if (g_logbuf) setvbuf(stdout, g_logbuf, _IOFBF, g_log_file ? 16 * 1024 : 256 * 1024);
    fprintf(stderr, "log: " DIR_ON_SD "/log.txt\n"
                    "D-pad/circle pad: move  A,B: jump, OK\nX,Y: run, back  R: shake (spin)  L: A\nSTART: pause  START+SELECT: stop\n"
                    "The first button you press ends the\nautomatic presses. HOME is off.\n");
    {   /* what one clock read costs here (an SVC; emulators may add ticks per call): the profiler and every guest
           timebase read pay it */
        const u64 a = svcGetSystemTick();
        for (int i = 0; i < 1000; i++) (void)svcGetSystemTick();
        const u64 b = svcGetSystemTick();
        fprintf(stderr, "svcGetSystemTick: %.0f ticks = %.2f us per call\n", (double)(b - a) / 1001.0, secs(b - a) / 1001.0 * 1e6);
        printf("3DS: svcGetSystemTick costs %.1f ticks = %.3f us per call (1000 calls)\n", (double)(b - a) / 1001.0, secs(b - a) / 1001.0 * 1e6);
#ifdef WII_FLAT_RAM
        unsigned n = 0;                          /* the float -> integer instructions of the optimized code: this CPU against the plain C */
        const unsigned bad = wii_fast_conv_check(&n);
        printf("3DS: number conversions: %u of %u differ%s\n", bad, n, bad ? " (WRONG)" : "");
        if (bad) fprintf(stderr, "number conversions: %u of %u WRONG\n", bad, n);
#endif
    }
    present();

    if (gx_citro_active()) {
        gx_citro_print_map(stdout);
        gx_citro_bench();
        printf("3DS: GX switches: stream %d, short shader paths %d, leave out off screen %d, EFB pixels %s, depth %s, smaller texture levels %d (also of textures that repeat %d), vertices in the order they are used %d, two textures a copy address %d\n", gx_citro_opt_stream, gx_citro_opt_fold,
               gx_citro_opt_cull, gx_citro_opt_efbfull ? "512x512" : gx_citro_opt_res == 512 ? "512x264" : gx_citro_opt_res ? "320x264" : "320x264 or 512x264 by the GPU's time", gx_citro_opt_zrev ? "reversed" : "forwards", wii_gx_opt_mips, wii_gx_opt_seams, wii_gx_opt_order, wii_gx_opt_copy_two);
        printf("3DS: GX switches: cull mode %d, parts of runs %d, equal vertices once %d\n", wii_gx_opt_cullface, wii_gx_opt_chunks && gx_citro_opt_chunks, wii_gx_opt_unify);
        printf("3DS: GX switches: merge %d (A/B alternation %d), EFB copies on the GPU %d, texture budget %.1f MB, small texture formats %d, "
               "fast vertex path %d, draw runs %d, GPU transform %d, frameskip %u\n",
               gx_citro_opt_merge, gx_citro_opt_ab, gx_citro_opt_copies, wii_launcher_gx_tex_budget / 1048576.0, wii_gx_opt_small_formats,
               wii_gx_opt_fast_vtx, wii_gx_opt_runs, wii_gx_opt_xf, gx_citro_opt_frameskip);
    }
    variant_start();
    const Result apt30 = APT_SetAppCpuTimeLimit(30);   /* core 1 for the two small threads below */
    aptSetHomeAllowed(false);                          /* no aptMainLoop: HOME / closing the lid would hang the game */
    aptSetSleepAllowed(false);
    const Result acc = g_tilt_on ? HIDUSER_EnableAccelerometer() : 0;
    if (R_FAILED(acc)) g_tilt_on = 0;
    printf("3DS: tilt: %s (0x%08lX)\n", g_tilt_on ? "the console's accelerometer" : "off", (unsigned long)acc);
    pad_start();
    printf("3DS: buttons: %s (APT 0x%08lX)\n", g_pad_core == 1 ? "polled on core 1" : g_pad_core == 2 ? "polled on core 2 (core 1 refused)" :
           "once per retrace (no poll thread)", (unsigned long)apt30);
    sound_start();
    sampler_start();
    if (g_samp_hz)
        printf("3DS: guest sampler: %s (%u samples/s, APT app CPU time limit 30%%: 0x%08lX)\n",
               g_samp_core == 1 ? "on, core 1" : g_samp_core == 2 ? "on, core 2 (core 1 refused)" : "could NOT start a thread",
               g_samp_hz, (unsigned long)g_samp_apt);
    else
        printf("3DS: guest sampler: off (--prof-sample 0)\n");
    g_t0 = g_last_tick = g_last_big = g_last_probe = svcGetSystemTick();
    report_start();
    wii_launcher_retrace_hook = heartbeat;
    wii_launcher_exit_hook = stop_and_wait;
    const int r = wii_launcher_main(argc, argv);   /* returns only on a setup error (bad args, missing files) */
    fprintf(stderr, "launcher setup failed (%d): see log.txt\n", r);
    stop_and_wait(r ? r : 1);
    return 0;
}
