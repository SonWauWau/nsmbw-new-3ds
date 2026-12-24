/*
 * wii_launcher.cpp - host launcher for the recompiled NSMBW main.dol (bring-up build).
 *
 *   wii_launcher [main.dol] [--game SMNE01] [--disc DIR] [--rels DIR] [--saves DIR] [--timeout SEC] [--poll N] [--max-events N] [--log-calls N] [--no-remote] [--gx-dump FILE] [--press SCRIPT]
 *
 * --disc DIR: extracted data partition (default private_disc, made by disc_import.py; wii_dvd.h). Required.
 * --saves DIR: NAND save folder (default private_saves, created; wii_isfs.h): the game's title dir and /tmp.
 *   wauwau's save data: keep private.
 * --rels DIR: prelinked REL modules (default private_rels, made by build/rel_prelink rels_layout.txt private_rels;
 *   wii_modules.h). Required: the recompiled code contains the modules at their module RAM addresses.
 * --dump-ram FILE: at the stop, writes guest RAM: MEM1 + module RAM (WII_MEM1_MAP_SIZE bytes) then MEM2. Game data: keep private.
 *
 * --log-calls N prints the first N guest calls as an indented call tree.
 * --log-calls-at R N prints N guest calls from guest VI retrace R on (e.g. one frame of a stall).
 * --gx-dump FILE writes the GX command stream and every display list to FILE (format: gx_dump.py).
 * --gx-frame K FILE (host): runs the GX front-end (wii_gx.c) with the software PICA model (wii_gx_soft.c) and writes
 *   the frame ending at EFB->XFB copy K (0-based) to FILE as binary PPM; guest RAM is read at drain time, as on 3DS.
 * --no-remote starts with no Wii Remote connected (default: one core remote on channel 0, no buttons; wii_wpad.h).
 * --press SCRIPT holds Wii Remote buttons at given guest VI retraces, e.g. "A+2@600-6000/120" (wii_input_script.h).
 *   wii_launcher [main.dol] --sig ADDR SIZE   prints the FNV-1a hash of guest code, for a new WII_HOOK.
 * --press-at FILE SCRIPT [--press-at ...]: the next script once the game reads FILE, frames counted from there; --stop-after-stages N
 *   stops N retraces after the last of them began.
 * --stop-at-retrace N stops (exit 2) when the guest VI retrace count reaches N (deterministic, unlike --timeout).
 * --nand DIR: NAND copy (default private_nand, nand_import.py). --deepest-chain FILE (default build/deepest_chain.txt).
 * --gx-thread / --gx-serial: GX front-end on its own thread (wii_gxthread.h; default on the 3DS = New 3DS core 2,
 *   off on the host) or at the retrace. The game then waits for GX only in GXDrawDone. Not with --gx-dump.
 * --wg-fast / --wg-slow: GX pipe store fast path (wii_wgpipe.h; default on for the 3DS, off on the host).
 * --prof-sample N (host): guest-stack sampler thread, N samples/s (wii_sampler.h); the 3DS runs it on core 1 (main.c).
 * --turbo (host): the game runs unpaced (idle sleeps become clock jumps, wii_irq.h): fast profiling runs.
 * --prof-rip FILE [--prof-rip-from R] (host): x86 PC samples every 1 ms CPU, from retrace R; tools/prof_rip.py.
 * --gx-hazard (host): which guest RAM GX reads changes when (one-frame-behind / GX-thread safety), see below.
 *
 * Portable (2026-12-12): the body is wii_launcher_main() (wii_launcher.h). The host build adds main() and runs the
 * guest on a pthread with a 512 MB mmap stack, catches crash signals and uses alarm() for --timeout.
 * On __3DS__ (3ds/launcher/source/main.c) the caller's thread is the boot fiber, there are no signals (a crash is
 * the system's exception screen), --timeout is checked at every guest retrace, and finish() hands the exit code to
 * wii_launcher_exit_hook (wait for START, then exit) instead of _Exit.
 *
 * Function-level HLE hooks (nsmbw_hle.cpp) are verified against the loaded DOL before the run.
 *
 * Loads the DOL into the translated guest memory, writes the boot globals (wii_boot.c), and calls
 * the recompiled entry point (_xstart, 0x80004050). No OS HLE exists yet, so the real SDK code runs
 * and touches hardware. Every first touch of a (hardware address, guest function, R/W) triple is
 * logged with the guest call stack; that list, in order, is the OS HLE worklist.
 *
 * Stops (and prints a summary) on: an invalid guest address, an unknown indirect-call target, `sc`
 * when 0x80000C00 is not the SDK sync handler,
 * a trap/crash signal, the same hardware register being read --poll times (a wait loop),
 * --max-events unique events, or --timeout seconds.
 *
 * Exit codes: 0 entry returned, 2 timeout, 3 bad address, 4 unknown indirect call, 5 poll loop,
 * 6 sc with an unknown handler, 9 unsupported thread situation, 7 event limit, 8 crash signal, 1 setup error,
 * 10 unimplemented IOS request, 11 idle with nothing that could wake a thread, 12 unmodelled WPAD function, 13 GX FIFO sink overflow/inconsistency (wii_gxfifo.h),
 * 14 DVD read outside the disc / unreadable file / unimplemented DVD command (wii_dvd.h),
 * 15 module link refused (unknown module, decoded bytes differ from private_rels, relink, OSUnlink; wii_modules.h).
 * 16 DSP mail or task the stand-in DSP does not model (wii_dsp.h).
 * 17 START + SELECT pressed (3DS launcher, 3ds/launcher/source/main.c).
 */
#include "ppc_recomp_shared.h"
#include "wii_mem.h"
#include "wii_funcs.h"
#include "wii_hle.h"
#include "wii_boot.h"
#include "wii_trace.h"
#include "wii_wpad.h"
#include "wii_input_script.h"
#include "wii_dsp.h"
#include "wii_ax.h"
#include "wii_axthread.h"
#include "wii_dvdthread.h"
#include "wii_audio.h"
#include "wii_gxfifo.h"
#include "wii_wgpipe.h"
#include "wii_sampler.h"
#include "wii_hooks.h"
#include "wii_threads.h"
#include "wii_ios.h"
#include "wii_os_dump.h"
#include "wii_irq.h"
#include "wii_dvd.h"
#include "wii_memstat.h"
#include <time.h>
#include "wii_modules.h"
#include "wii_isfs.h"
#include "wii_launcher.h"
#include "wii_prof.h"
#include "wii_gx.h"
#include "wii_gxthread.h"
#ifndef __3DS__
#include "wii_gx_soft.h"
#endif
#include <algorithm>

#ifndef __3DS__
#include <pthread.h>
#include <sys/mman.h>
#include <signal.h>
#include <sys/time.h>
#include <ucontext.h>
#ifdef __linux__
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <linux/perf_event.h>
#include <fcntl.h>
#endif
#include <unistd.h>
#endif
static void print_stack_depths();
#ifndef __3DS__
static void rip_write();
static void rip_start();
static void rip_stop();                  /* the counter off (before its thread ends) */
static unsigned g_rip_from;              /* --prof-rip-from R: start at guest retrace R (e.g. only the world map) */
static bool g_rip_armed;
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

static const char* hw_block(uint32_t addr)
{
    uint32_t p = addr & WII_PHYS_MASK;
    if (p >= 0x0C000000u && p < 0x0C001000u) return "CP (command processor)";
    if (p >= 0x0C001000u && p < 0x0C002000u) return "PE (pixel engine)";
    if (p >= 0x0C002000u && p < 0x0C003000u) return "VI (video)";
    if (p >= 0x0C003000u && p < 0x0C004000u) return "PI (interrupts/reset)";
    if (p >= 0x0C004000u && p < 0x0C005000u) return "MI (memory interface)";
    if (p >= 0x0C005000u && p < 0x0C006000u) return "DSP/ARAM";
    if (p >= 0x0C006000u && p < 0x0C006400u) return "DI (disc, GC legacy)";
    if (p >= 0x0C006400u && p < 0x0C006800u) return "SI (serial/pads)";
    if (p >= 0x0C006800u && p < 0x0C006C00u) return "EXI";
    if (p >= 0x0C006C00u && p < 0x0C006D00u) return "AI (audio)";
    if (p >= 0x0C008000u && p < 0x0C009000u) return "GX FIFO (WG pipe)";
    if (p >= 0x0D000000u && p < 0x0D000010u) return "IPC (IOS mailbox)";
    if (p >= 0x0D000000u && p < 0x0D000400u) return "Hollywood regs";
    if (p >= 0x0D006000u && p < 0x0D007000u) {          /* Wii maps DI/SI/EXI/AI here */
        if (p < 0x0D006400u) return "DI (disc)";
        if (p < 0x0D006800u) return "SI (serial/pads)";
        if (p < 0x0D006C00u) return "EXI";
        return "AI (audio)";
    }
    if (p >= 0x0D800000u && p < 0x0D800400u) return "Hollywood regs (8xx)";
    return "?";
}

struct Event {
    const char* kind;      /* "MMIO", "FAULT" */
    char rw;
    unsigned size;
    uint32_t addr;
    uint64_t value;        /* written value, or 0 */
    std::string func;      /* innermost guest function */
    std::string chain;
};

static std::vector<Event> g_events;
static std::map<std::tuple<uint32_t, std::string, char>, size_t> g_seen;
static std::unordered_map<uint32_t, uint64_t> g_reads;
static unsigned long long g_mmio_total;
unsigned long long wii_launcher_hw_accesses(void) { return g_mmio_total + wii_wg_fast_stores; }
static FILE* g_gx_dump;                 /* --gx-dump */
static bool g_gx_on;                    /* wii_gx front-end running (backend set, or --gx-frame) */
/* GX thread (wii_gxthread.h): --gx-thread / --gx-serial; default on for the 3DS (core 2), off on the host */
#ifdef __3DS__
static int g_gx_thread_opt = 1;
static const size_t kGxRing = (size_t)1 << 20;
#else
static int g_gx_thread_opt = 0;
static const size_t kGxRing = (size_t)8 << 20;
#endif
static bool g_gx_threaded;
#ifndef __3DS__
static unsigned g_sample_hz;            /* --prof-sample N (host): guest-stack samples per second (wii_sampler.h) */
static void* sampler_thread(void*)
{
    const long ns = 1000000000L / (long)g_sample_hz;
    for (;;) { wii_sampler_take(); struct timespec ts = {0, ns}; nanosleep(&ts, nullptr); }
    return nullptr;
}
#endif
/* GX pipe store fast path (wii_wgpipe.h): --wg-fast / --wg-slow. Default on for the 3DS; off on the host, where the
 * hook path records every new (address, guest function) pair for the event list (not with --gx-hazard). */
/* sound mixing (wii_axthread.h): on the 3DS on its own thread, core 2 above the GX thread (core 1 only gets 30 %) */
#ifdef __3DS__
static int g_ax_mode = WII_AX_THREAD;
static int g_dvd_mode = WII_DVD_THREAD;                  /* disc reads (wii_dvdthread.h) */
#else
static int g_ax_mode = WII_AX_SYNC;
static int g_dvd_mode = WII_DVD_SYNC;
#endif
static int g_ax_core = 2;
static int g_wg_direct_opt = 1;          /* GX thread: pipe stores straight into its ring (wii_gxfifo.h) */
#ifdef __3DS__
static int g_wg_fast_opt = 1;
#else
static int g_wg_fast_opt = 0;
#endif
extern int (*nsmbw_gx_send_hook)(void);
extern int (*nsmbw_gx_done_hook)(uint64_t wait_ns);
extern void (*nsmbw_ram_written_hook)(uint32_t addr, uint32_t len);
extern int (*nsmbw_tile_known_hook)(uint32_t name);
extern unsigned long long nsmbw_coins_drawn, nsmbw_coins_kept, nsmbw_tiles_put;
extern int nsmbw_opt_collide, nsmbw_opt_drawskip, nsmbw_opt_dof;
static int gx_no_tiles;                      /* --gx-no-tiles: moving tiles and coins as the game draws them (A/B): they stand still */
#ifdef __3DS__
#define GX_HAZARD_ON false
#else
#define GX_HAZARD_ON g_hz_on
#endif
#ifndef __3DS__
#if !defined(__3DS__) && defined(WII_FLAT_RAM)
#include "wii_gx_writers.h"                 /* --gx-writers FILE */
#define GX_WRITERS
#endif
static void hz_report();                /* --gx-hazard */
static bool g_hz_on, g_hz_w1_pending;
static void hz_first_gx_write();
static void hz_stream_bytes(unsigned n, uint64_t value);
#endif
static const char* g_dump_ram;          /* --dump-ram */
static unsigned long long g_gx_drained;  /* GX stream bytes taken by the consumer */
static unsigned long long g_sc_count;
static unsigned g_poll_limit = 2000000u;
static unsigned g_max_events = 400u;
static unsigned g_timeout = 30u;
static uint32_t g_stop_retrace;         /* --stop-at-retrace */
/* --press-at FILE SCRIPT (repeatable): the button script changes when the game reads a file (its path contains FILE), one stage after
 * the other. Unlike fixed retraces this reaches the same scenes whatever loading costs. */
struct PressStage { const char* file; const char* script; };
static std::vector<PressStage> g_stages;
static size_t g_stage;
static uint32_t g_stage_stop;           /* --stop-after-stages N */
static uint64_t g_stage_t0;
extern void (*nsmbw_dvd_read_hook)(const char* path, uint32_t retrace);
static void stage_file(const char* path, uint32_t retrace)
{
    if (g_stage >= g_stages.size() || !std::strstr(path, g_stages[g_stage].file)) return;
    char err[200];
    wii_input_script_parse(g_stages[g_stage].script, err, sizeof err);      /* checked at the start */
    wii_input_script_origin(retrace);
    g_stage++;
    std::printf("stage %zu (%s) at retrace %u, %.2f s after the start\n", g_stage, g_stages[g_stage - 1].file, retrace, (wii_irq_now_ns() - g_stage_t0) / 1e9);
    if (g_stage == g_stages.size() && g_stage_stop) g_stop_retrace = retrace + g_stage_stop;
}
static const char* g_deepest_path = "build/deepest_chain.txt";
static struct timespec g_t0;            /* launcher start, for the speed line */

/* setup time per step (2026-12-12: the 3DS spent ~43 s before _xstart, cause unknown): "setup: <step> X s" */
static double g_setup_last;
static void setup_mark(const char* step)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    const double now = (t.tv_sec - g_t0.tv_sec) + (t.tv_nsec - g_t0.tv_nsec) / 1e9;
    std::printf("setup: %-34s %6.2f s (at %.2f s)\n", step, now - g_setup_last, now);
    g_setup_last = now;
}
#ifdef __3DS__
#define HOST_NAME "3DS"
#else
#define HOST_NAME "x86 host"
#endif
void (*wii_launcher_retrace_hook)(unsigned count);

/* wii_prof clock: 3DS system ticks (svcGetSystemTick, declared by ppc_context.h WII-PATCH 4h), host nanoseconds */
#ifdef __3DS__
static uint64_t prof_clock() { return svcGetSystemTick(); }
static double prof_hz() { return 268111856.0; }
static const double kProfPerSec = 268111856.0;
#else
static double prof_hz() { return 1e9; }
static uint64_t prof_clock() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static const double kProfPerSec = 1e9;
#endif

static void print_prof()
{
#ifdef WII_COUNT_REGIONS
    {
        const unsigned long long* h = wii_region_hits, t = h[0] + h[1] + h[2] + h[3];
        printf("guest memory accesses: %llu; MEM1 %.1f%%, MEM2 %.1f%%, locked cache %.1f%%, other %.1f%%\n", t,
               100.0 * h[0] / (t ? t : 1), 100.0 * h[1] / (t ? t : 1), 100.0 * h[2] / (t ? t : 1), 100.0 * h[3] / (t ? t : 1));
    }
#endif
    wii_prof_flush();
    const uint64_t total = wii_prof_total();
    if (!total) return;
    std::printf("time split (wii_prof, %.1f s on the %s; exclusive, interrupt areas include the guest handlers):\n ", total / kProfPerSec, HOST_NAME);
    for (unsigned i = 0; i < WII_PROF_N; i++)
        if (wii_prof_ticks[i]) std::printf(" %s %.1f%%", wii_prof_names[i], 100.0 * (double)wii_prof_ticks[i] / (double)total);
    uint32_t ctx[WII_PROF_MAX_THREADS]; uint64_t tk[WII_PROF_MAX_THREADS];
    const unsigned n = std::min(wii_prof_threads(ctx, tk, WII_PROF_MAX_THREADS), (unsigned)WII_PROF_MAX_THREADS);
    std::vector<unsigned> order(n);
    for (unsigned i = 0; i < n; i++) order[i] = i;
    std::sort(order.begin(), order.end(), [&](unsigned a, unsigned b) { return tk[a] > tk[b]; });
    std::printf("\n  guest code by thread (OSContext, see the thread list):");
    for (unsigned i : order)
        if (tk[i]) std::printf(" 0x%08X %.1f%%", ctx[i], 100.0 * (double)tk[i] / (double)total);
    std::printf("%s\n", wii_prof_errors ? "  (profiler errors!)" : "");
}
void (*wii_launcher_exit_hook)(int code);

/* RAM + speed for the 3DS budget (HANDOFF item 13). Guest pages: non-zero 4 KB pages at the stop (see wii_memstat.h). */
static void print_ram_speed()
{
    const WiiMemRegionStat m1 = wii_memstat_region(wii_mem1, WII_MEM1_SIZE);
    const WiiMemRegionStat mr = wii_memstat_region(wii_mem1 + WII_MEM1_SIZE, WII_MEM1_MAP_SIZE - WII_MEM1_SIZE);
    const WiiMemRegionStat m2 = wii_memstat_region(wii_mem2, WII_MEM2_SIZE);
    const double MB = 1024.0 * 1024.0, P = WII_MEMSTAT_PAGE;
    std::printf("RAM guest (non-zero 4 KB pages at the stop): MEM1 %.1f of %.0f MB (top used 0x%08zX), module RAM %.1f of %.0f MB "
                "(top 0x%08zX), MEM2 %.1f of %.0f MB (top 0x%08zX); total %.1f of %.0f MB\n",
                m1.used * P / MB, m1.pages * P / MB, (size_t)0x80000000u + m1.highest_end,
                mr.used * P / MB, mr.pages * P / MB, (size_t)0x80000000u + WII_MEM1_SIZE + mr.highest_end,
                m2.used * P / MB, m2.pages * P / MB, (size_t)WII_MEM2_BASE + m2.highest_end,
                (m1.used + mr.used + m2.used) * P / MB, (m1.pages + mr.pages + m2.pages) * P / MB);
    size_t rss, hwm;
    wii_memstat_host(&rss, &hwm);
    if (rss || hwm) std::printf("RAM host (x86 launcher, includes the 64 MB fiber stacks reserved per thread and the trace tables): RSS %.1f MB, peak %.1f MB\n",
                rss / 1024.0, hwm / 1024.0);
    print_stack_depths();
    struct timespec t1; clock_gettime(CLOCK_MONOTONIC, &t1);
    const double sec = (t1.tv_sec - g_t0.tv_sec) + (t1.tv_nsec - g_t0.tv_nsec) / 1e9;
    std::printf("speed (" HOST_NAME "; host build: guest code at $OPT (default -O0) + call tracing, NOT a 3DS number): %.1f s wall, %.2f M guest calls/s, %.1f retraces/s delivered "
                "(59.94 = full speed; %llu dropped while behind); idle (all threads asleep, waiting for a retrace) %.0f%% of wall time\n",
                sec, sec > 0 ? wii_trace_calls / sec / 1e6 : 0.0, sec > 0 ? wii_irq_vi.fired / sec : 0.0, wii_irq_vi.dropped,
                sec > 0 ? 100.0 * (double)wii_irq_slept_ns / 1e9 / sec : 0.0);
}

#ifdef WII_FLAT_RAM
static std::map<std::string, unsigned long long> g_odd;
#endif
#ifndef __3DS__
static void sim_stop();
#endif
static void print_summary()
{
#ifndef __3DS__
    rip_stop();
#endif
    if (wii_axthread_mode() == WII_AX_THREAD) {              /* the last list is mixed before anything looks at RAM or the sound */
        wii_axthread_wait();
        const WiiAxThreadStats* t = wii_axthread_stats();
        std::printf("sound thread: %llu lists, busy %.0f ms, the game waited %llu times, %.0f ms\n", (unsigned long long)t->lists,
                    t->busy_ticks / prof_hz() * 1e3, (unsigned long long)t->waits, t->wait_ticks / prof_hz() * 1e3);
    }
    wii_axthread_stop();
    if (wii_dvdthread_mode() != WII_DVD_SYNC) {
        WiiDvdThreadStats t;
        const unsigned open = wii_dvdthread_open();
        wii_dvdthread_stop(); wii_dvdthread_stats(&t);
        std::printf("disc thread: %llu reads, %.1f MB, busy %.0f ms, at most %u open (%u at the end), %u cancelled; the game had nothing else to do for %.0f ms (%llu times)\n",
                    (unsigned long long)t.reads, t.bytes / 1048576.0, t.busy_ticks / prof_hz() * 1e3, t.max_open, open, t.cancelled,
                    t.wait_ticks / prof_hz() * 1e3, (unsigned long long)t.waits);
    }
    std::printf("\n==== summary ====\n");
#ifdef WII_FLAT_RAM
    for (const auto& o : g_odd) std::printf("FAST-ODD total %s %llu\n", o.first.c_str(), o.second);
#endif
    std::printf("guest calls: %llu, hardware accesses: %llu, unique events: %zu, sc: %llu\n",
                wii_trace_calls, g_mmio_total, g_events.size(), g_sc_count);
    std::printf("guest threads (fibers): %u, context switches: %llu\n", wii_threads_fiber_count(), wii_threads_switches());
    std::printf("VI retraces delivered: %llu (dropped while behind: %llu)\n", wii_irq_vi.fired, wii_irq_vi.dropped);
    std::printf("AI interrupts delivered: %llu (dropped while behind: %llu), AX frames (command lists to the DSP): %llu\n",
                wii_irq_ai.fired, wii_irq_ai.dropped, (unsigned long long)wii_dsp_frames());
    std::printf("AX voices (wii_ax.h): %llu lists, %llu PB passes, %llu voice-frames, %llu voices ended, %llu loops; mixer: %llu bus additions, "
                "%llu voice-frames 4-tap (played linear), %llu low-pass, %llu biquad, %llu time delay (not modelled), limiter %llu frames, "
                "%llu samples clipped, peak %u\n",
                (unsigned long long)wii_ax_stats.lists, (unsigned long long)wii_ax_stats.pbs, (unsigned long long)wii_ax_stats.voice_frames,
                (unsigned long long)wii_ax_stats.voices_ended, (unsigned long long)wii_ax_stats.loops,
                (unsigned long long)wii_ax_stats.mixed, (unsigned long long)wii_ax_stats.src4tap, (unsigned long long)wii_ax_stats.lpf,
                (unsigned long long)wii_ax_stats.biquad, (unsigned long long)wii_ax_stats.itd, (unsigned long long)wii_ax_stats.limited,
                (unsigned long long)wii_ax_stats.clipped, (unsigned)wii_ax_stats.peak);
    std::printf("sound out: %llu stereo samples mixed into the ring, %llu played, %llu dropped (ring full), %u gaps, %llu samples of silence\n",
                (unsigned long long)wii_audio_stats.pushed, (unsigned long long)wii_audio_stats.pulled, (unsigned long long)wii_audio_stats.dropped,
                (unsigned)wii_audio_stats.gaps, (unsigned long long)wii_audio_stats.silence);
    wii_audio_wav_close();
#ifndef __3DS__
    sim_stop();
#endif
    {
        wii_gxfifo_end_frame();                     /* hand over what this partial frame queued (dump stays complete) */
        if (g_gx_threaded) {
            wii_gxthread_stop();                     /* everything sent is processed; GX state is ours again */
            const WiiGxThreadStats* t = wii_gxthread_stats();
            timespec t1; clock_gettime(CLOCK_MONOTONIC, &t1);
            const double wall = (t1.tv_sec - g_t0.tv_sec) + (t1.tv_nsec - g_t0.tv_nsec) / 1e9;
            std::printf("GX thread: %.1f MB through the ring, busy %.1f s (%.0f%% of %.0f s wall), %llu pieces; game waited in "
                        "GXDrawDone %llu of %llu times, %.1f s; ring full %llu times, %.1f s; %llu publishes, %llu wakeups\n",
                        t->bytes / 1048576.0, t->busy_ticks / kProfPerSec, wall > 0 ? 100.0 * t->busy_ticks / kProfPerSec / wall : 0.0, wall,
                        (unsigned long long)t->pieces, (unsigned long long)t->sync_waits, (unsigned long long)t->syncs,
                        t->sync_ticks / kProfPerSec, (unsigned long long)t->full_waits, t->full_ticks / kProfPerSec,
                        (unsigned long long)t->publishes, (unsigned long long)t->wakeups);
        }
        const WiiGxFifoStats* gs = wii_gxfifo_stats();
        std::printf("GX FIFO: %llu WG bytes, %llu bursts, stream %llu bytes (%llu drained, %s), %llu display lists (%llu bytes), "
                    "%llu ring wraps, %llu pad bytes dropped, peak stream %zu bytes, %zu still queued\n",
                    (unsigned long long)gs->wg_bytes, (unsigned long long)gs->bursts, (unsigned long long)gs->stream_bytes,
                    (unsigned long long)g_gx_drained, g_gx_dump ? "written to --gx-dump" : "not rendered: no GX backend yet",
                    (unsigned long long)gs->list_records, (unsigned long long)gs->list_bytes, (unsigned long long)gs->wraps,
                    (unsigned long long)gs->pad_dropped, gs->stream_peak, wii_gxfifo_stream_pending());
        if (g_gx_dump) std::fflush(g_gx_dump);
    }
    if (g_gx_on) wii_gx_print_stats(stdout);
#ifndef __3DS__
    hz_report();
#endif
    std::printf("DVD: %llu reads, %llu bytes from the disc folder\n", wii_dvd_reads(), wii_dvd_bytes());
    print_ram_speed();
    print_prof();
    if (wii_sampler_samples()) wii_sampler_report(stdout, "", 0, 40);
    std::printf("HLE worklist (innermost guest function at its first hardware touch, in order):\n");
    std::vector<std::string> order;
    std::map<std::string, std::vector<std::string>> blocks;
    for (const Event& e : g_events) {
        auto it = blocks.find(e.func);
        if (it == blocks.end()) { order.push_back(e.func); it = blocks.emplace(e.func, std::vector<std::string>{}).first; }
        std::string b = e.kind[0] == 'F' ? std::string("bad address") : std::string(hw_block(e.addr));
        bool have = false;
        for (auto& x : it->second) have |= (x == b);
        if (!have) it->second.push_back(b);
    }
    for (size_t i = 0; i < order.size(); i++) {
        std::string bl;
        for (auto& b : blocks[order[i]]) bl += (bl.empty() ? "" : ", ") + b;
        const Event* first = nullptr;
        for (const Event& e : g_events) if (e.func == order[i]) { first = &e; break; }
        std::printf("  %3zu. %-14s [%s]  via %s\n", i + 1, order[i].c_str(), bl.c_str(), first ? first->chain.c_str() : "");
    }
    std::printf("HLE hooks called:\n");
    for (const WiiHook* h = wii_hook_first(); h; h = h->next)
        if (h->calls) std::printf("  0x%08X %-28s %llu calls\n", h->addr, h->name, h->calls);
    std::fflush(stdout);
}

static PPCContext g_ctx;

static void print_regs()
{
    const PPCContext& c = wii_threads_live_ctx() ? *wii_threads_live_ctx() : g_ctx;
    std::printf("guest registers (running fiber; may lag inside a function):\n");
    const PPCRegister* r[32] = {&c.r0, &c.r1, &c.r2, &c.r3, &c.r4, &c.r5, &c.r6, &c.r7,
        &c.r8, &c.r9, &c.r10, &c.r11, &c.r12, &c.r13, &c.r14, &c.r15,
        &c.r16, &c.r17, &c.r18, &c.r19, &c.r20, &c.r21, &c.r22, &c.r23,
        &c.r24, &c.r25, &c.r26, &c.r27, &c.r28, &c.r29, &c.r30, &c.r31};
    for (int i = 0; i < 32; i++) std::printf("  r%-2d %08X%s", i, r[i]->u32, (i % 8 == 7) ? "\n" : "");
    std::printf("  lr %08X  ctr %08X  msr %08X\n", (uint32_t)c.lr, c.ctr.u32, wii_msr);
}

#ifndef __3DS__
static void rip_stop();
#endif
/* "sub_X+0xOFF" for a guest code address, using the recompiled function list. */
static std::vector<uint32_t> g_func_addrs;
static const char* code_label(uint32_t a)
{
    static char buf[64];
    if (g_func_addrs.empty()) {
        for (const PPCFuncMapping* m = PPCFuncMappings; m->host; m++) g_func_addrs.push_back((uint32_t)m->guest);
        std::sort(g_func_addrs.begin(), g_func_addrs.end());
    }
    auto it = std::upper_bound(g_func_addrs.begin(), g_func_addrs.end(), a);
    if (it == g_func_addrs.begin() || a - *(it - 1) > 0x10000) { std::snprintf(buf, sizeof buf, "0x%08X", a); return buf; }
    std::snprintf(buf, sizeof buf, "sub_%08X+0x%X", *(it - 1), a - *(it - 1));
    return buf;
}

[[noreturn]] static void finish(int code, const char* why)
{
#ifndef __3DS__
    rip_stop();                          /* the profile ends here, not after the reports below */
#endif
    std::printf("\n==== stop: %s (exit %d) ====\n", why, code);
    wii_trace_print(stdout, 24);
    print_regs();
    wii_os_dump_threads(stdout, code_label);
    print_summary();
    if (g_dump_ram) {
        FILE* f = std::fopen(g_dump_ram, "wb");
        const bool ok = f && std::fwrite(wii_mem1, 1, WII_MEM1_MAP_SIZE, f) == WII_MEM1_MAP_SIZE &&
                        std::fwrite(wii_mem2, 1, WII_MEM2_SIZE, f) == WII_MEM2_SIZE;
        if (f) std::fclose(f);
        std::printf("guest RAM %s %s\n", ok ? "written to" : "could NOT be written to", g_dump_ram);
    }
#ifdef GX_WRITERS
    gw_stop();
#endif
#ifndef __3DS__
    rip_write();
#endif
    std::fflush(stdout);
    if (wii_launcher_exit_hook) wii_launcher_exit_hook(code);   /* 3DS: wait for START, then exit; never returns */
    std::_Exit(code);
}

void wii_launcher_stop(int code, const char* why) { finish(code, why); }

#ifndef __3DS__
/* --lockstep FILE [EVERY]: page checksums of the guest RAM at every EVERY-th retrace, without what may differ between
 * ppc/ and ppc_opt/ (tools/ppc_opt.py): thread stacks and the register images in OSThread. tools/lockstep.sh compares. */
static FILE* g_lock; static unsigned g_lock_every = 10;
static void lockstep_sample(uint32_t count)
{
    wii_axthread_wait();
    wii_dvdthread_wait(UINT64_MAX);                          /* the oldest open read is in RAM, in both modes */
    static std::vector<uint8_t> a, b;
    a.assign(wii_mem1, wii_mem1 + WII_MEM1_MAP_SIZE); b.assign(wii_mem2, wii_mem2 + WII_MEM2_SIZE);
    auto blank = [&](uint32_t from, uint32_t to) {
        for (uint32_t x = from; x < to; x++) {
            const uint32_t p = x & 0x3FFFFFFFu;
            if (p < a.size()) a[p] = 0; else if (p - WII_MEM2_PHYS < b.size()) b[p - WII_MEM2_PHYS] = 0;
        }
    };
    uint32_t n = 0;
    for (uint32_t t = wii_load_u32(0x800000DCu); t && n < 64; t = wii_load_u32(t + 0x2FC), n++) {
        const uint32_t hi = wii_load_u32(t + 0x304), lo = wii_load_u32(t + 0x308);
        if (lo < hi && hi - lo < 0x100000) blank(lo, hi);
        blank(t, t + 0x2C8);
    }
    std::vector<uint32_t> h{count, n};
    for (auto* m : {&a, &b})
        for (size_t p = 0; p < m->size(); p += 4096) {
            uint64_t x = 0xCBF29CE484222325ull;
            for (size_t i = 0; i < 4096; i += 8) { uint64_t v; std::memcpy(&v, &(*m)[p + i], 8); x = (x ^ v) * 0x100000001B3ull; x ^= x >> 29; }
            h.push_back((uint32_t)(x ^ x >> 32));
        }
    std::fwrite(h.data(), 4, h.size(), g_lock);
}
#endif

#ifdef WII_FLAT_RAM
/* WII_FAST_CHECK builds (wii_fast.h): a fast access outside guest RAM. One line per function, then it is done checked. */
extern "C" void wii_fast_miss(uint32_t addr, const char* fn)
{
    static std::map<std::string, unsigned> seen;
    if (!seen[fn]++) std::printf("FAST-MISS %s 0x%08X\n", fn, addr);
}
/* The same builds: an access of n bytes at an address that is not a multiple of n (does the game rely on the CPU doing that?). */
extern "C" void wii_fast_odd(uint32_t addr, uint32_t n, const char* fn)
{
    if (!g_odd[fn]++) std::printf("FAST-ODD %s %u bytes at 0x%08X\n", fn, n, addr);
}
#endif

/* Every guest VI retrace (nsmbw_hle.cpp __VIRetraceHandler HLE, guest fiber). */
static void on_retrace(uint32_t count)
{
#ifndef __3DS__
    if (g_lock && count % g_lock_every == 0) lockstep_sample(count);
#endif
#ifdef GX_WRITERS
    g_gw_retrace = count;
#endif
    if (g_stop_retrace && count >= g_stop_retrace) finish(2, "--stop-at-retrace reached");
#ifdef __3DS__
    if (g_timeout) {                      /* no alarm() on the 3DS: wall clock, checked once per frame */
        struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
        if ((unsigned long long)(t.tv_sec - g_t0.tv_sec) >= g_timeout) finish(2, "timeout (--timeout)");
    }
#endif
#ifndef __3DS__
    if (g_rip_from && count >= g_rip_from) rip_start();
#endif
    if (wii_launcher_retrace_hook) wii_launcher_retrace_hook(count);
}

/* In front of g_seen: (addr, rw, name pointer) already looked up. wii_trace_frame returns stable pointers ("?" or a
 * recompiled function's name), so a hit is a key g_seen already holds. Measured 2026-12-12: 23 M hardware accesses
 * in 25 s on the host for 264 unique events; the string + map lookup per access was 8.9% of the run (12% on 3DS). */
struct SeenFast { uint32_t addr; char rw; const char* func; };
static SeenFast g_seen_fast[1024];

static void record(const char* kind, char rw, uint32_t addr, unsigned size, uint64_t value)
{
    const char* fn = wii_trace_frame(0);
    SeenFast& fast = g_seen_fast[(addr ^ (addr >> 10) ^ (unsigned)((uintptr_t)fn >> 3) ^ (unsigned)rw) & 1023];
    if (fast.func == fn && fast.addr == addr && fast.rw == rw) return;
    fast = SeenFast{addr, rw, fn};
    std::string func = fn;
    auto key = std::make_tuple(addr, func, rw);
    if (g_seen.count(key)) return;
    char chain[512];
    wii_trace_chain(chain, sizeof chain, 6);
    g_seen.emplace(key, g_events.size());
    g_events.push_back(Event{kind, rw, size, addr, value, func, chain});
    if (rw == 'W')
        std::printf("[%4zu] %s W%u 0x%08X = 0x%llX  %-22s %s\n", g_events.size(), kind, size * 8, addr,
                    (unsigned long long)value, hw_block(addr), chain);
    else
        std::printf("[%4zu] %s R%u 0x%08X        %-22s %s\n", g_events.size(), kind, size * 8, addr, hw_block(addr), chain);
    if (g_events.size() >= g_max_events) finish(7, "event limit reached (--max-events)");
}

static uint64_t on_mmio_load(uint32_t addr, unsigned size)
{
    g_mmio_total++;
    record("MMIO", 'R', addr, size, 0);
    uint64_t gx;
    const bool modelled = wii_gxfifo_load(addr, size, &gx);    /* modelled register: never a wait loop */
    if (!modelled && ++g_reads[addr] >= g_poll_limit) {
        char why[128];
        std::snprintf(why, sizeof why, "0x%08X (%s) read %u times: wait loop on hardware", addr, hw_block(addr), g_poll_limit);
        finish(5, why);
    }
    return modelled ? gx : 0;
}

static void on_mmio_store(uint32_t addr, unsigned size, uint64_t value)
{
    g_mmio_total++;
    record("MMIO", 'W', addr, size, value);
    wii_gxfifo_store(addr, size, value);                        /* WG pipe + PI FIFO registers (wii_gxfifo.h) */
}

/* GX write-gather pipe (wii_mem.h WII_WGPIPE_LINE, ~15000 stores per frame): counted and sunk into the GX FIFO
 * without the generic MMIO dispatch. The host also records the first store per guest function in the event list;
 * the 3DS has no call chains to record (no tracing), so it skips that. */
static void on_wgpipe_store(uint32_t addr, unsigned size, uint64_t value)
{
    g_mmio_total++;
#ifndef __3DS__
    record("MMIO", 'W', addr, size, value);
    if (g_hz_w1_pending) hz_first_gx_write();
    if (g_hz_on) hz_stream_bytes(size, value);
#endif
    wii_gxfifo_store(addr, size, value);
}

static void on_fault(uint32_t addr, unsigned size, int is_store)
{
    record("FAULT", is_store ? 'W' : 'R', addr, size, 0);
    char why[96];
    std::snprintf(why, sizeof why, "%s of %u bytes at invalid guest address 0x%08X", is_store ? "store" : "load", size, addr);
    finish(3, why);
}

static void on_ios_fatal(const char* why) { finish(10, why); }
static unsigned g_isfs_logged;
static void on_ios_log(const char* line)
{
    if (g_isfs_logged < 300) std::printf("       isfs %s\n", line);
    if (++g_isfs_logged == 300) std::printf("       isfs: further requests not logged\n");
}
static void on_irq_fatal(const char* why) { finish(11, why); }
static void on_wpad_fatal(const char* why) { finish(12, why); }
static void on_gx_fatal(const char* why) { finish(13, why); }
static void on_dvd_fatal(const char* why) { finish(14, why); }
extern void (*nsmbw_module_fatal_hook)(const char*);
extern void (*nsmbw_retrace_hook)(uint32_t count);
static void on_module_fatal(const char* why) { finish(15, why); }
extern void (*nsmbw_dsp_fatal_hook)(const char*);
extern uint32_t nsmbw_log_calls_at;
extern unsigned long long nsmbw_log_calls_n;
static void on_dsp_fatal(const char* why) { finish(16, why); }

/* GX stream consumer until a GX backend exists: counts, and writes to --gx-dump if given.
 * Dump: "WIIGXDMP", u32 version 1, then records {u32 type (1 stream, 2 display list), u32 frame,
 * u32 guest addr (0 for stream), u32 len, len bytes}, all big-endian. */
static void gx_dump_record(uint32_t type, uint32_t frame, uint32_t addr, const uint8_t* d, size_t n)
{
    const uint32_t h[4] = { type, frame, addr, (uint32_t)n };
    uint8_t b[16];
    for (int i = 0; i < 4; i++) { b[4*i] = h[i] >> 24; b[4*i+1] = h[i] >> 16; b[4*i+2] = h[i] >> 8; b[4*i+3] = (uint8_t)h[i]; }
    if (std::fwrite(b, 1, 16, g_gx_dump) != 16 || std::fwrite(d, 1, n, g_gx_dump) != n) finish(1, "--gx-dump: write failed");
}
const struct WiiGxBackend* wii_launcher_gx_backend;
unsigned long wii_launcher_gx_tex_budget = 4ul << 20;
#ifndef __3DS__
static WiiGxSoft g_gx_soft;                  /* --gx-frame K FILE: software PICA model renders copy K */
static const char* g_gx_frame_path;
static bool g_gx_frame_written;
#endif
#ifndef __3DS__
/* --gx-hazard (host): could the GX front-end run one frame behind the game (on another core) without reading data
 * the game changes meanwhile? wii_gx runs on a null backend that takes the 3DS paths (GPU transform offered, frames
 * drawn); every guest RAM range it asks for while processing frame N's stream (display lists, vertex arrays, XF
 * loads, textures) is hashed then, and again at the next retrace (= the end of the window in which a GX thread
 * would still be reading it while the game runs frame N+1). A range whose bytes changed = a possible race. Ranges
 * are what wii_gx asks for (array spans up to the largest index), so this over-counts, never under-counts. */
struct HzRange { uint32_t addr, len; uint64_t h; int kind; };
static std::vector<HzRange> g_hz;
static std::unordered_map<uint64_t, uint32_t> g_hz_seen;
static unsigned long long g_hz_frames, g_hz_bad_frames, g_hz_ranges, g_hz_bad_ranges, g_hz_bytes, g_hz_bad_bytes;
static std::map<uint32_t, std::pair<uint32_t, unsigned>> g_hz_where;   /* changed range start -> (len, frames) */
static unsigned long long g_hz_bucket_n[8], g_hz_bucket_b[8], g_hz_bucket_read[8];
static int hz_bucket(uint32_t kind) { return kind < 8 ? (int)kind : 0; }
static const char* hz_bucket_name(int b) { static const char* k[] = {"?", "texture", "TLUT", "vertex array", "XF indexed load", "display list", "?", "?"}; return k[b]; }
static uint64_t hz_hash(const uint8_t* p, uint32_t n)
{
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    uint32_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; std::memcpy(&w, p + i, 8); h = (h ^ w) * 0xFF51AFD7ED558CCDull; h ^= h >> 29; }
    for (; i < n; i++) { h = (h ^ p[i]) * 0x100000001B3ull; }
    return h;
}
static uint8_t* hz_alloc_v(void*, unsigned bytes, unsigned nidx, uint16_t** idx)
{
    static std::vector<uint8_t> v; static std::vector<uint16_t> ix;
    if (v.size() < bytes) v.resize(bytes);
    if (ix.size() < nidx) ix.resize(nidx);
    *idx = ix.data();
    return v.data();
}
static bool g_gx_null;                       /* --gx-null: this backend (the 3DS paths, nothing drawn) without the hazard checks */
static uint8_t* hz_vc_pool(void*, size_t* bytes) { *bytes = 6u << 20; return (uint8_t*)std::aligned_alloc(16, *bytes); }
static int hz_begin(void*) { return 1; }
static void hz_draw(void*, const WiiPicaState*, const WiiPicaVtx*, unsigned, const uint16_t*, unsigned) {}
static void hz_copy(void*, const WiiGxCopy*, int) {}
static void* hz_tex_alloc(void*, unsigned w, unsigned h, unsigned, uint8_t** data) { *data = (uint8_t*)std::malloc((size_t)w * h * 4 + 64); return *data; }
static void hz_tex_upload(void*, void*) {}
static void hz_tex_free(void*, void* t) { std::free(t); }
static void hz_xf_draw(void*, const WiiPicaState*, const WiiGxXf*, const uint8_t*, unsigned, const uint16_t*, unsigned) {}
static void hz_check(uint32_t retrace)
{
    unsigned long long bad = 0, badb = 0, tot = 0;
    for (const HzRange& r : g_hz) {
        const uint8_t* p = wii_translate(r.addr, r.len);
        tot += r.len;
        g_hz_bucket_read[hz_bucket(r.kind)]++;
        if (p && hz_hash(p, r.len) == r.h) continue;
        bad++; badb += r.len;
        g_hz_bucket_n[hz_bucket(r.kind)]++; g_hz_bucket_b[hz_bucket(r.kind)] += r.len;
        auto& w = g_hz_where[r.addr]; w.first = std::max(w.first, r.len); w.second++;
        if (g_hz_bad_ranges + bad <= 40 || (r.kind != WII_GX_RAM_XF_LOAD && g_hz_bucket_n[hz_bucket(r.kind)] <= 12))
            std::printf("gx hazard: retrace %u: %s 0x%08X + %u changed since the last retrace\n", retrace, hz_bucket_name(hz_bucket(r.kind)), r.addr, r.len);
    }
    if (!g_hz.empty()) g_hz_frames++;
    g_hz_ranges += g_hz.size(); g_hz_bytes += tot;
    if (bad) { g_hz_bad_frames++; g_hz_bad_ranges += bad; g_hz_bad_bytes += badb; }
    g_hz.clear(); g_hz_seen.clear();
}
/* Window 1 = from the retrace to the guest's first WG-pipe write of the next frame: the time a GX thread could
 * process frame N while the game runs, if the game waited for it at its first GX command of frame N+1. */
static unsigned long long g_hz_w1_frames, g_hz_w1_bad_frames, g_hz_w1_bad[8];
static double g_hz_t_gx, g_hz_t_w1, g_hz_t_w2, g_hz_t_mark;
static double hz_now() { timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);   /* CPU time: the idle nanosleep is not game work */ return t.tv_sec + t.tv_nsec * 1e-9; }
static void hz_check_w1()
{
    unsigned long long bad = 0;
    for (const HzRange& r : g_hz) {
        const uint8_t* p = wii_translate(r.addr, r.len);
        if (p && hz_hash(p, r.len) == r.h) continue;
        bad++; g_hz_w1_bad[hz_bucket(r.kind)]++;
        if (g_hz_w1_bad_frames < 6) std::printf("gx hazard: before the first GX write: %s 0x%08X + %u changed\n", hz_bucket_name(hz_bucket(r.kind)), r.addr, r.len);
    }
    g_hz_w1_frames++;
    if (bad) g_hz_w1_bad_frames++;
}
/* Concurrent-GX estimate: a GX thread that consumes the stream while the game writes it (as the Wii GPU does) at a
 * uniform cost per byte; frame time = max(game, GX finish) vs serial game + GX, for GX:game cost ratios k (the
 * 3DS ratio differs from the host's, so a few are simulated). Timeline in host time (a proxy). */
static std::vector<std::pair<double, unsigned>> g_hz_tl;   /* (time since frame start, stream bytes so far) */
static unsigned g_hz_fb, g_hz_fb_last;
static double g_hz_frame_t0;
static const double g_hz_k[4] = { 0.5, 1.0, 1.5, 2.0 };
/* first change, during this frame, of a range the previous frame's GX read (small ranges only: XF indexed loads,
 * display lists, arrays <= 4 KB; big vertex spans changed in 6 frames of the run, see "changed" above) */
static double g_hz_fc = -1;
static unsigned long long g_hz_fc_none;
static void hz_first_change(double t)
{
    if (g_hz_fc >= 0) return;
    for (const HzRange& r : g_hz) {
        if (r.len > 4096) continue;
        const uint8_t* p = wii_translate(r.addr, r.len);
        if (!p || hz_hash(p, r.len) != r.h) { g_hz_fc = t; return; }
    }
}
static double g_hz_dd = -1;          /* first GXDrawDone (BP 0x45000002 sent) of this frame: game time into it */
static unsigned g_hz_dd_bytes;
static unsigned long long g_hz_dd_frames, g_hz_dd_bad;
static void hz_stream_bytes(unsigned n, uint64_t value)
{
    g_hz_fb += n;
    if (n == 4 && (uint32_t)value == 0x45000002u && g_hz_dd < 0 && g_hz_frame_t0 > 0) {
        g_hz_dd = hz_now() - g_hz_frame_t0; g_hz_dd_bytes = g_hz_fb; g_hz_dd_frames++;
        /* GX-thread design check: has the game changed ANY range the previous frame's GX read (big spans too)
           before this GXDrawDone? Then a GX thread still working on that frame would read changed data. */
        unsigned bad = 0;
        for (const HzRange& r : g_hz) {
            const uint8_t* p = wii_translate(r.addr, r.len);
            if (p && hz_hash(p, r.len) == r.h) continue;
            if (!bad++ && g_hz_dd_bad < 8) std::printf("gx hazard: changed BEFORE GXDrawDone: %s 0x%08X + %u\n", hz_bucket_name(hz_bucket(r.kind)), r.addr, r.len);
        }
        if (bad) g_hz_dd_bad++;
    }
    if (g_hz_fb - g_hz_fb_last >= 256 && g_hz_frame_t0 > 0) {
        g_hz_fb_last = g_hz_fb;
        const double t = hz_now() - g_hz_frame_t0;
        g_hz_tl.push_back({ t, g_hz_fb });
        hz_first_change(t);
    }
}
struct HzFrame { double game, gx, fc, dd; unsigned dd_bytes; std::vector<std::pair<double, unsigned>> tl; };   /* fc: first change of the previous frame's GX data, game time into this frame */
static std::vector<HzFrame> g_hz_fr;
static void hz_frame_done(double game, double gx)          /* game: the frame's guest time; gx: its GX (null) time */
{
    if (g_hz_fb && game > 0) {
        if (g_hz_fc < 0) g_hz_fc_none++;
        g_hz_tl.push_back({ game, g_hz_fb });
        g_hz_fr.push_back({ game, gx, g_hz_fc < 0 ? game : g_hz_fc, g_hz_dd < 0 ? game : g_hz_dd, g_hz_dd < 0 ? g_hz_fb : g_hz_dd_bytes, std::move(g_hz_tl) });
    }
    g_hz_tl.clear(); g_hz_fb = g_hz_fb_last = 0; g_hz_fc = -1; g_hz_dd = -1;
}
static void hz_concurrent_report()
{
    double sg = 0, sx = 0;
    for (const HzFrame& f : g_hz_fr) { sg += f.game; sx += f.gx; }
    if (sg <= 0 || sx <= 0) return;
    /* pipeline model: GX of frame N consumes bytes as they are written; the game waits for it either at its next
     * retrace (trail = 0: concurrent only) or at the first change of frame N's data in frame N+1 (trail = 1) */
    for (int trail = 0; trail < 4; trail++)              /* 2: concurrent, the game also waits at its GXDrawDone; 3: ONLY there */
    for (int j = 0; j < 4; j++) {
        const double s = g_hz_k[j] * sg / sx;           /* GX time scale giving a run-wide GX:game ratio of k */
        double ser = 0, t = 0, gxdone = 0;
        for (size_t i = 0; i < g_hz_fr.size(); i++) {
            const HzFrame& f = g_hz_fr[i];
            const double X = f.gx * s, per = X / f.tl.back().second;
            const double S = t, sync = trail == 1 ? f.fc : 0;     /* the game waits here for the previous frame's GX */
            const double stall = trail == 3 ? 0 : std::max(0.0, gxdone - (S + sync));
            double c = gxdone, stall2 = 0, at_dd = -1; unsigned prev = 0;
            for (const auto& e : f.tl) {
                const double arrive = S + e.first + (e.first >= sync ? stall : 0) + (trail >= 2 && e.first > f.dd ? stall2 : 0);
                c = std::max(c, arrive) + (e.second - prev) * per; prev = e.second;
                if (trail >= 2 && at_dd < 0 && e.second >= f.dd_bytes) {   /* GXDrawDone: wait for GX to get here */
                    at_dd = c; stall2 = std::max(0.0, c - (S + f.dd + stall));
                }
            }
            gxdone = c; t = S + f.game + stall + stall2; ser += f.game + X;
        }
        const double con = std::max(t, gxdone);
        std::printf("gx hazard: %s GX estimate, GX:game cost %.1f: %.2fx faster than serial (%zu frames)\n",
                    trail == 1 ? "concurrent + trailing" : trail == 2 ? "concurrent, game waits at GXDrawDone too," : trail == 3 ? "GX thread, game waits ONLY at GXDrawDone," : "concurrent", g_hz_k[j], ser / con, g_hz_fr.size());
    }
    {
        double fcs = 0; size_t early = 0;
        for (const HzFrame& f : g_hz_fr) { fcs += f.fc / f.game; if (f.fc < 0.05 * f.game) early++; }
        double dds = 0, ddb = 0;
        for (const HzFrame& f : g_hz_fr) { dds += f.dd / f.game; ddb += (double)f.dd_bytes / f.tl.back().second; }
        std::printf("gx hazard: GXDrawDone in %llu frames, at %.0f%% of the frame's game time, after %.0f%% of its stream bytes (mean); "
                    "%llu frames changed the previous frame's GX data before it\n",
                    g_hz_dd_frames, 100 * dds / g_hz_fr.size(), 100 * ddb / g_hz_fr.size(), g_hz_dd_bad);
        std::printf("gx hazard: first change of the previous frame's GX data at %.0f%% of the frame's game time (mean; "
                    "%zu frames before 5%%, %llu frames with no change)\n", 100 * fcs / g_hz_fr.size(), early, g_hz_fc_none);
    }
    /* when in the frame the stream is written: share of the frame's guest time at which 25/50/75% of its bytes exist */
    double q[3] = { 0, 0, 0 }; size_t nq = 0;
    for (const HzFrame& f : g_hz_fr) {
        const unsigned B = f.tl.back().second; int k = 0;
        for (const auto& e : f.tl) while (k < 3 && e.second >= B * (k + 1) / 4) q[k++] += e.first / f.game;
        nq++;
    }
    if (nq) std::printf("gx hazard: stream written by %.0f%% / %.0f%% / %.0f%% of the frame's game time (25/50/75%% of its bytes, mean)\n",
                        100 * q[0] / nq, 100 * q[1] / nq, 100 * q[2] / nq);
}
static void hz_first_gx_write()
{
    g_hz_w1_pending = false;
    const double t = hz_now(); g_hz_t_w1 += t - g_hz_t_mark; g_hz_t_mark = t;
    hz_check_w1();
}
static void hz_report()
{
    if (!g_hz_on) return;
    std::printf("gx hazard: window retrace -> first GX write of the next frame: %llu frames, %llu with a changed range "
                "(texture %llu, TLUT %llu, vertex array %llu, XF indexed load %llu, display list %llu)\n",
                g_hz_w1_frames, g_hz_w1_bad_frames, g_hz_w1_bad[1], g_hz_w1_bad[2], g_hz_w1_bad[3], g_hz_w1_bad[4], g_hz_w1_bad[5]);
    hz_concurrent_report();
    const double tot = g_hz_t_gx + g_hz_t_w1 + g_hz_t_w2;
    if (tot > 0) std::printf("gx hazard: host time: GX (null backend) %.1f%%, game before its first GX write %.1f%%, game after it %.1f%%\n",
                             100 * g_hz_t_gx / tot, 100 * g_hz_t_w1 / tot, 100 * g_hz_t_w2 / tot);
    std::printf("gx hazard: %llu frames, %llu with a changed range; %llu ranges read (%.1f MB), %llu changed (%.1f MB)\n",
                g_hz_frames, g_hz_bad_frames, g_hz_ranges, g_hz_bytes / 1048576.0, g_hz_bad_ranges, g_hz_bad_bytes / 1048576.0);
    unsigned shown = 0;
    for (const auto& e : g_hz_where) if (shown++ < 60) std::printf("gx hazard: 0x%08X + %u changed in %u frames\n", e.first, e.second.first, e.second.second);
    for (int b = 0; b < 8; b++)
        if (g_hz_bucket_read[b]) std::printf("gx hazard: %s: %llu changed ranges (%.1f MB), %llu read\n", hz_bucket_name(b), g_hz_bucket_n[b], g_hz_bucket_b[b] / 1048576.0, g_hz_bucket_read[b]);
}
#endif
static const uint8_t* gx_ram(uint32_t addr, uint32_t len)
{
    const uint8_t* p = wii_translate(addr, len);
#ifdef GX_WRITERS
    gw_read(p, len, wii_gx_ram_kind);
#endif
#ifndef __3DS__
    if (g_hz_on && p && len) {
        const uint64_t key = (uint64_t)addr << 32 | len;
        if (g_hz_seen.emplace(key, 1).second) g_hz.push_back({ addr, len, hz_hash(p, len), wii_gx_ram_kind });
    }
#endif
    return p;
}
/* after wii_gx_run (serial: game thread; GX thread mode: GX thread) */
static void gx_after_run()
{
#ifndef __3DS__
    if (g_gx_frame_path && g_gx_soft.frame && !g_gx_frame_written) {
        g_gx_frame_written = true;
        FILE* f = std::fopen(g_gx_frame_path, "wb");
        if (f) {
            std::fprintf(f, "P6\n%d %d\n255\n", g_gx_soft.frame_w, g_gx_soft.frame_h);
            std::fwrite(g_gx_soft.frame, 1, (size_t)g_gx_soft.frame_w * g_gx_soft.frame_h * 3, f);
            std::fclose(f);
            std::printf("GX: wrote copy %lld to %s (%dx%d, software PICA model)\n", (long long)g_gx_soft.target,
                        g_gx_frame_path, g_gx_soft.frame_w, g_gx_soft.frame_h);
        }
    }
#endif
}
static void on_gx_stream(uint32_t frame, const uint8_t* d, size_t n)
{
    g_gx_drained += n;
    if (g_gx_dump) gx_dump_record(1, frame, 0, d, n);
#ifndef __3DS__
    double hz_t0 = 0;
    if (g_hz_on) {
        hz_t0 = hz_now();
        if (g_hz_t_mark > 0 && !g_hz_w1_pending) g_hz_t_w2 += hz_t0 - g_hz_t_mark;
        else if (g_hz_t_mark > 0) g_hz_t_w1 += hz_t0 - g_hz_t_mark;    /* no GX write in the whole frame */
        hz_check(frame);
    }
#endif
    if (g_gx_on) {
        wii_prof_enter(WII_PROF_GX);
        wii_gx_run(d, n);
        wii_prof_leave();
#ifndef __3DS__
        if (g_hz_on) {
            g_hz_t_mark = hz_now(); g_hz_t_gx += g_hz_t_mark - hz_t0; g_hz_w1_pending = true;
            hz_frame_done(g_hz_frame_t0 > 0 ? hz_t0 - g_hz_frame_t0 : 0, g_hz_t_mark - hz_t0);
            g_hz_frame_t0 = g_hz_t_mark;
        }
#endif
        gx_after_run();
    }
}
#ifndef __3DS__
static int g_gx_tid;                     /* Linux id of the GX thread (--prof-rip-gx) */
static bool g_stream_hash_on; static uint64_t g_stream_hash = 0xCBF29CE484222325ull, g_stream_hashed;
#endif
/* GX thread: every published stream byte, in order, on the GX thread (wii_gxthread.h) */
static void gx_thread_consume(const uint8_t* d, size_t n)
{
#ifndef __3DS__
    if (!g_gx_tid) g_gx_tid = (int)syscall(SYS_gettid);
    if (g_stream_hash_on)                                    /* --gx-stream-hash: A/B of the pipe paths, one line per 16 MB */
        for (size_t i = 0; i < n; i++) {
            g_stream_hash = (g_stream_hash ^ d[i]) * 0x100000001B3ull;
            if (!(++g_stream_hashed & 0xFFFFFF)) std::printf("GX stream hash %llu MB %016llX\n", (unsigned long long)(g_stream_hashed >> 20), (unsigned long long)g_stream_hash);
        }
#endif
    g_gx_drained += n;
    wii_gx_run(d, n);
    gx_after_run();
}
/* the game's GXDrawDone (nsmbw_hle.cpp): wait for the GX thread; charged to "GX backend" (= time GX holds the game) */
static void gx_sync()
{
    wii_prof_enter(WII_PROF_GX);
    wii_gxfifo_flush();
    wii_gxthread_sync();
#ifdef GX_WRITERS
    gw_window();
#endif
    wii_prof_leave();
}
/* --gx-dd-idle (default on the 3DS): the game sleeps in the idle loop instead, where interrupts are delivered meanwhile
 * (nsmbw_hle.cpp GXDrawDone); --gx-dd-block: gx_sync, the default on the host: runs that compare (turbo, lockstep) stay the same */
#ifdef __3DS__
static bool g_gx_dd_idle = true;
#else
static bool g_gx_dd_idle;
#endif
static uint32_t g_gx_mark;
/* --gx-dd-late N (tests on the PC): the GX thread counts as done N ms after the send at the earliest, as on a slow console */
static uint64_t g_gx_late_ns, g_gx_due;
static int gx_done(uint64_t ns)
{
    if (g_gx_late_ns) {
        uint64_t t = wii_irq_now_ns();
        if (t < g_gx_due) {
            if (!ns) return 0;
            wii_irq_sleep_ns(ns < g_gx_due - t ? ns : g_gx_due - t);
            t = wii_irq_now_ns();
            if (t < g_gx_due) return 0;
        }
    }
    wii_prof_enter(WII_PROF_GX);
    const int r = wii_gxthread_wait(g_gx_mark, ns);
    wii_prof_leave();
    return r;
}
static int gx_send()
{
    if (!g_gx_dd_idle) { gx_sync(); return 1; }
    wii_gxfifo_flush();
    g_gx_mark = wii_gxthread_send();
    if (g_gx_late_ns) g_gx_due = wii_irq_now_ns() + g_gx_late_ns;
    return gx_done(0);
}
static void on_gx_list(uint32_t frame, uint32_t addr, const uint8_t* d, size_t n)
{
    if (g_gx_dump) gx_dump_record(2, frame, addr, d, n);
}

static void* on_missing_func(uint32_t guest)
{
    char why[96];
    std::snprintf(why, sizeof why, "indirect call to 0x%08X, which is not a recompiled function", guest);
    finish(4, why);
}

/* The Wii SDK uses `sc` only to reach the handler __OSInitSystemCall copies to 0x80000C00:
 *   mfspr r9,HID0; ori r10,r9,8; mtspr HID0,r10; isync; sync; nop; nop; mtspr HID0,r9; rfi
 * i.e. a full sync (DCFlushRange/DCStoreRange end with it). Host memory is coherent, so that is a
 * no-op. Anything else installed there stops the run with a dump. */
static void on_threads_fatal(const char* why, uint32_t osctx)
{
    char buf[200];
    std::snprintf(buf, sizeof buf, "threads: %s (OSContext 0x%08X)", why, osctx);
    finish(9, buf);
}

static void on_sc()
{
    static int checked = 0;
    if (!checked) {
        static const uint32_t want[] = {0x7D30FAA6u, 0x612A0008u, 0x7D50FBA6u, 0x4C00012Cu, 0x7C0004ACu};
        bool ok = true, rfi = false;
        for (unsigned i = 0; i < 5; i++) ok &= wii_load_u32(0x80000C00u + 4 * i) == want[i];
        for (unsigned i = 5; i < 16; i++) rfi |= wii_load_u32(0x80000C00u + 4 * i) == 0x4C000064u;
        if (!ok || !rfi) {
            std::printf("system call vector at 0x80000C00:");
            for (unsigned i = 0; i < 16; i++) std::printf(" %08X", wii_load_u32(0x80000C00u + 4 * i));
            std::printf("\n");
            finish(6, "sc executed and 0x80000C00 is not the known SDK sync handler");
        }
        std::printf("       sc: 0x80000C00 holds the SDK sync handler, treating sc as a no-op (first in %s)\n", wii_trace_frame(0));
        checked = 1;
    }
    g_sc_count++;
}

#ifndef __3DS__
static void on_signal(int sig)
{
    if (sig == SIGALRM) finish(2, "timeout (--timeout)");
    char why[96];
    std::snprintf(why, sizeof why, "host signal %d (%s): trap or crash in recompiled code", sig, strsignal(sig));
    finish(8, why);
}

/* --prof-rip FILE (host, 2026-12-14): where the guest thread's x86 time goes, exact to the instruction. SIGPROF every
 * 1 ms of process CPU time records the interrupted RIP; at the stop FILE gets "anchor <address of wii_launcher_main>"
 * and "<rip> <count>" lines. tools/prof_rip.py symbolizes them with nm (sub_XXXXXXXX = recompiled guest function).
 * Build for it: OPT=-O2 TRACE=0 EXTRA=-DWII_PS_FAST_MADD B=build/launcher_prof ./build_launcher.sh (3DS-like). */
static const char* g_rip_path;
/* --prof-rip-instr N (Linux): a sample every N instructions of the guest thread alone (perf counter) instead of 1 ms of the
 * whole process: Azahar charges by instruction, and the GX thread is left out. */
static unsigned g_rip_instr;
static int g_rip_fd = -1;
static bool g_rip_gx;                    /* --prof-rip-gx: the GX thread instead of the game's (needs --gx-thread, --prof-rip-instr, --prof-rip-from) */
static int g_rip_area = -1;              /* --prof-rip-area N: only while wii_prof area N runs (2 = AI interrupt) */
static uint64_t* g_rip_buf;
static const size_t kRipMax = (size_t)16 << 20;
static size_t g_rip_n;
/* --prof-stack FILE (host, instead of --prof-rip's buffer): the call chain of every sample, tools/prof_stack.py adds up what each function
 * costs with all it calls. Records: count, then the addresses, innermost first. */
static const char* g_stack_path;
#ifdef __linux__
#include <execinfo.h>
static void stack_sample()
{
    void* bt[64]; const int n = backtrace(bt, 64);
    if (n < 3) return;
    const size_t at = __atomic_fetch_add(&g_rip_n, (size_t)n - 1, __ATOMIC_RELAXED);
    if (at + n > kRipMax) return;
    g_rip_buf[at] = (uint64_t)(n - 2);                  /* bt[0..]: here, the handler or the signal frame */
    for (int i = 2; i < n; i++) g_rip_buf[at + i - 1] = (uint64_t)bt[i];
}
#endif
static void on_sigprof(int, siginfo_t*, void* uc)
{
    if (g_rip_area >= 0 && wii_prof_area_now != g_rip_area) {
#ifdef __linux__
        if (g_rip_fd >= 0) ioctl(g_rip_fd, PERF_EVENT_IOC_REFRESH, 1);
#endif
        return;
    }
#ifdef __linux__
    if (g_stack_path) { stack_sample(); if (g_rip_fd >= 0) ioctl(g_rip_fd, PERF_EVENT_IOC_REFRESH, 1); return; }
#endif
    const size_t i = __atomic_fetch_add(&g_rip_n, 1, __ATOMIC_RELAXED);
    if (i < kRipMax) g_rip_buf[i] = (uint64_t)((ucontext_t*)uc)->uc_mcontext.gregs[REG_RIP];
#ifdef __linux__
    if (g_rip_fd >= 0) ioctl(g_rip_fd, PERF_EVENT_IOC_REFRESH, 1);
#endif
}
/* --turbo (host): no idle sleep, the guest clock jumps instead (wii_irq.h), timebase from the same clock */
#ifndef __3DS__
/* --sound-sim MS FILE: the 3DS case on the host, in real time: every retrace costs MS of CPU (busy wait) and a pretend
 * sound device reads the ring (384 samples every 12 ms) into FILE, so the demand clock runs with the real game. */
static double g_sim_ms;
static FILE* g_sim_file;
static volatile bool g_sim_run;
static uint32_t g_sim_bytes;
static uint64_t host_ns() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void* sim_device(void*)
{
    int16_t b[2 * 384];
    for (uint64_t next = host_ns(); g_sim_run; next += 12000000) {
        const uint64_t now = host_ns();
        if (next > now) { timespec t = { (time_t)((next - now) / 1000000000), (long)((next - now) % 1000000000) }; nanosleep(&t, nullptr); }
        wii_audio_pull(b, 384);
        g_sim_bytes += 4 * (uint32_t)std::fwrite(b, 4, 384, g_sim_file);
    }
    return nullptr;
}
static void sim_retrace(uint32_t) { const uint64_t end = host_ns() + (uint64_t)(g_sim_ms * 1e6); while (host_ns() < end) {} }
static void sim_start()
{
    if (!g_sim_file) return;
    g_sim_run = true;
    wii_irq_ai_want = wii_audio_want;
    wii_launcher_retrace_hook = sim_retrace;
    pthread_t t; pthread_create(&t, nullptr, sim_device, nullptr); pthread_detach(t);
}
static void sim_stop()
{
    if (!g_sim_run) return;
    g_sim_run = false; usleep(40000);
    const uint32_t v[4] = { g_sim_bytes + 36, 32000, 128000, g_sim_bytes };
    static const long at[4] = { 4, 24, 28, 40 };
    for (int i = 0; i < 4; i++) { std::fseek(g_sim_file, at[i], SEEK_SET); std::fwrite(&v[i], 4, 1, g_sim_file); }
    std::fclose(g_sim_file); g_sim_file = nullptr;
}
#endif
static uint64_t turbo_timebase() { wii_timebase_reads++; const uint64_t ns = wii_irq_now_ns(); return ns / 1000000000ull * 60750000ull + ns % 1000000000ull * 60750000ull / 1000000000ull; }
static void rip_start()
{
    if (!g_rip_path || g_rip_armed) return;
    g_rip_armed = true;
    g_rip_buf = (uint64_t*)std::malloc(kRipMax * sizeof(uint64_t));
    if (!g_rip_buf) { g_rip_path = nullptr; return; }
    struct sigaction sa{};
    sa.sa_sigaction = on_sigprof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, nullptr);
#ifdef __linux__
    if (g_rip_instr) {
        struct perf_event_attr a; std::memset(&a, 0, sizeof a);
        a.type = PERF_TYPE_HARDWARE; a.size = sizeof a; a.config = PERF_COUNT_HW_INSTRUCTIONS; a.sample_period = g_rip_instr;
        a.disabled = 1; a.exclude_kernel = 1; a.exclude_hv = 1;
        if (g_rip_gx && !g_gx_tid) std::printf("--prof-rip-gx: no GX thread yet\n");
        const int tid = g_rip_gx && g_gx_tid ? g_gx_tid : (int)syscall(SYS_gettid);
        g_rip_fd = (int)syscall(__NR_perf_event_open, &a, tid, -1, -1, 0);
        if (g_rip_fd >= 0) {
            const struct f_owner_ex own = { F_OWNER_TID, (pid_t)tid };
            signal(SIGIO, SIG_IGN);      /* sent instead when the signal queue is full: would end the program */
            fcntl(g_rip_fd, F_SETFL, O_ASYNC); fcntl(g_rip_fd, F_SETSIG, SIGPROF); fcntl(g_rip_fd, F_SETOWN_EX, &own);
            ioctl(g_rip_fd, PERF_EVENT_IOC_REFRESH, 1);
            return;
        }
        std::printf("--prof-rip-instr: no perf counter here, 1 ms samples\n");
    }
#endif
    struct itimerval it{};
    it.it_interval.tv_usec = 1000; it.it_value.tv_usec = 1000;
    setitimer(ITIMER_PROF, &it, nullptr);
}
static void rip_stop()
{
#ifdef __linux__
    if (g_rip_fd >= 0) ioctl(g_rip_fd, PERF_EVENT_IOC_DISABLE, 0);
#endif
}
static void rip_write()
{
    if (!g_rip_path || !g_rip_buf) return;
    struct itimerval it{};
    setitimer(ITIMER_PROF, &it, nullptr);
#ifdef __linux__
    if (g_rip_fd >= 0) { ioctl(g_rip_fd, PERF_EVENT_IOC_DISABLE, 0); close(g_rip_fd); g_rip_fd = -1; }
#endif
    const size_t n = std::min(g_rip_n, kRipMax);
    if (!g_stack_path) std::sort(g_rip_buf, g_rip_buf + n);
    FILE* f = std::fopen(g_rip_path, "w");
    if (!f) { std::printf("--prof-rip: cannot write %s\n", g_rip_path); return; }
    extern int wii_launcher_main(int, char**);
    std::fprintf(f, "anchor %llx\n", (unsigned long long)(uintptr_t)&wii_launcher_main);
    if (g_stack_path) {
        for (size_t i = 0; i < n && g_rip_buf[i] && i + g_rip_buf[i] < n; i += g_rip_buf[i] + 1) {
            for (size_t k = 1; k <= g_rip_buf[i]; k++) std::fprintf(f, "%llx ", (unsigned long long)g_rip_buf[i + k]);
            std::fputc('\n', f);
        }
        std::fclose(f); g_rip_path = nullptr;
        return;
    }
    for (size_t i = 0; i < n;) {
        size_t j = i;
        while (j < n && g_rip_buf[j] == g_rip_buf[i]) j++;
        std::fprintf(f, "%llx %zu\n", (unsigned long long)g_rip_buf[i], j - i);
        i = j;
    }
    std::fclose(f);
    std::printf("--prof-rip: %zu samples written to %s\n", n, g_rip_path);
    g_rip_path = nullptr;
}
static void install_signals()
{
    static char altstack[1 << 16];
    stack_t ss{};
    ss.ss_sp = altstack; ss.ss_size = sizeof altstack;
    sigaltstack(&ss, nullptr);
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int s : {SIGSEGV, SIGILL, SIGTRAP, SIGBUS, SIGFPE, SIGABRT, SIGALRM}) sigaction(s, &sa, nullptr);
}
#endif

static void on_hook_first_call(const WiiHook* h)
{
    char chain[512];
    wii_trace_chain(chain, sizeof chain, 6);
    std::printf("       HLE %s (0x%08X): %s  [%s]\n", h->name, h->addr, h->note, chain);
}

static void* g_boot_stack;                 /* guest thread stack (host: mmap'd here so its depth can be measured; 3DS: none) */
static const size_t kBootStack = (size_t)512 << 20;

static void print_stack_depths()
{
    size_t d[64];
    const unsigned n = wii_threads_stack_depths(d, 64);
    std::printf("host stack peak (" HOST_NAME "; host build: guest code at $OPT (default -O0); pages touched / painted): boot thread %zu KB; fibers:",
                g_boot_stack ? wii_memstat_stack_depth(g_boot_stack, kBootStack) / 1024 : (size_t)0);
    for (unsigned i = 0; i < n && i < 64; i++) std::printf(" %zu", d[i] / 1024);
    std::printf(" KB\n");
    /* deepest guest chain, for tools/stack_arm.py (sums the 3DS -fstack-usage frames along it) */
    if (!wii_trace_max_depth) return;      /* no call tracing (3DS build) */
    std::printf("deepest guest call stack: %u frames (written to %s)\n", wii_trace_max_depth, g_deepest_path);
    if (FILE* f = std::fopen(g_deepest_path, "w")) {
        const unsigned n = wii_trace_max_depth < WII_TRACE_MAX ? wii_trace_max_depth : WII_TRACE_MAX;
        for (unsigned i = 0; i < n; i++) std::fprintf(f, "%s\n", wii_trace_deepest[i]);
        std::fclose(f);
    }
}

static void* guest_thread(void*)
{
#ifndef __3DS__
    install_signals();    /* sigaltstack is per thread */
    alarm(g_timeout);
#ifdef GX_WRITERS
    gw_start();
#endif
    if (!g_rip_from) rip_start();          /* --prof-rip */
#endif
    /* PPCFPSCRRegister caches the host FP control word and writes it back whole on mtfsf/flush-mode
       changes. It must be seeded from this thread's real MXCSR/FPSCR, otherwise the first guest
       mtfsf writes 0 into the exception masks and a guest float divide by zero traps (SIGFPE).
       Every host thread that runs guest code needs this. */
    g_ctx.fpscr.loadFromHost();
#ifdef __3DS__
    /* Flush-to-zero + default NaN + round to nearest. The Wii SDK runs the game with FPSCR[NI] = 1 (flush), and the ARM11's
     * VFP needs support code for subnormal operands without it. Threads start with the kernel's value (logged here). */
    std::printf("3DS: FPSCR at the start 0x%08X -> 0x03000000 (flush to zero, default NaN, nearest)\n", g_ctx.fpscr.csr);
    g_ctx.fpscr.setcsr(g_ctx.fpscr.csr = 0x03000000u);
#else
    g_ctx.fpscr.disableFlushMode();       /* once here: ppc_opt drops the per-function checks (no Wii code turns it on) */
#endif
    wii_prof_clock = prof_clock;          /* time split from here on (wii_prof.h) */
    wii_gx_clock = prof_clock;            /* GX phases, 1 draw in 64 timed (wii_gx.h) */
    wii_prof_thread(0);
    wii_sampler_ctx = &g_ctx;             /* boot fiber; wii_threads.cpp moves it at every switch */
#ifndef __3DS__
    if (g_sample_hz) { pthread_t t; pthread_create(&t, nullptr, sampler_thread, nullptr); pthread_detach(t); }
#endif
    setup_mark("guest thread start");
    std::printf("calling _xstart (0x80004050)\n");
    std::fflush(stdout);
    wii_call_guest(_xstart, g_ctx, wii_mem1);
    finish(0, "_xstart returned");
}

int wii_launcher_main(int argc, char** argv)
{
    clock_gettime(CLOCK_MONOTONIC, &g_t0);
    const char* dol_path = "main.dol";
    const char* game = "SMNE01";
    uint32_t sig_addr = 0, sig_size = 0;
    bool no_remote = false;
    const char* press = nullptr;
    const char* gx_dump_path = nullptr;
    int gx_hash_textures = 0, gx_no_reports = 0;
    const char* disc_dir = "private_disc";
    const char* rels_dir = "private_rels";
    const char* saves_dir = "private_saves";
    const char* nand_dir = "private_nand";
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> const char* { if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a value\n", a.c_str()); std::exit(1); } return argv[++i]; };
        if (a == "--game") game = next();
        else if (a == "--timeout") g_timeout = (unsigned)std::strtoul(next(), nullptr, 0);
        else if (a == "--poll") g_poll_limit = (unsigned)std::strtoul(next(), nullptr, 0);
        else if (a == "--sig") { sig_addr = (uint32_t)std::strtoul(next(), nullptr, 0); sig_size = (uint32_t)std::strtoul(next(), nullptr, 0); }
        else if (a == "--log-calls") wii_trace_log_calls = std::strtoull(next(), nullptr, 0);
        else if (a == "--max-events") g_max_events = (unsigned)std::strtoul(next(), nullptr, 0);
        else if (a == "--no-remote") no_remote = true;
        else if (a == "--gx-dump") gx_dump_path = next();
#ifndef __3DS__
        else if (a == "--gx-frame-before") g_gx_soft.before = std::strtoll(next(), nullptr, 0);   /* frames drawn before it (their copies into textures) */
        else if (a == "--gx-frame") { g_gx_soft.target = std::strtoll(next(), nullptr, 0); g_gx_frame_path = next(); }
        else if (a == "--gx-hazard") g_hz_on = true;
        else if (a == "--gx-null") g_gx_null = true;
        else if (a == "--gx-tex-mb") wii_launcher_gx_tex_budget = std::strtoul(next(), nullptr, 0) << 20;   /* texture cache, MB; 24 as on the 3DS: only then does it keep what a level uses */
        else if (a == "--gx-stream-hash") g_stream_hash_on = true;
        else if (a == "--prof-rip") g_rip_path = next();
        else if (a == "--prof-stack") g_rip_path = g_stack_path = next();
#ifdef GX_WRITERS
        else if (a == "--gx-writers-keep") g_gw_keep = (unsigned)std::atoi(next());
        else if (a == "--gx-writers") g_gw_path = next();     /* host: who stores into data the GX thread read (wii_gx_writers.h) */
#endif
        else if (a == "--sound-sim") {
            g_sim_ms = std::strtod(next(), nullptr);
            g_sim_file = std::fopen(next(), "wb");
            if (!g_sim_file) { std::fprintf(stderr, "cannot write the --sound-sim file\n"); return 1; }
            static const uint8_t h[44] = { 'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,2,0,0,0,0,0,0,0,0,0,4,0,16,0,'d','a','t','a',0,0,0,0 };
            std::fwrite(h, 1, 44, g_sim_file);
        }
        else if (a == "--turbo") { wii_irq_turbo = 1; wii_timebase_hook = turbo_timebase; }
        else if (a == "--lockstep") {
            g_lock = std::fopen(next(), "wb");
            if (!g_lock) { std::fprintf(stderr, "cannot write the --lockstep file\n"); return 1; }
            wii_irq_turbo = 1; wii_timebase_hook = turbo_timebase; wii_irq_virtual_ns = 1000000000ull;
        }
        else if (a == "--lockstep-every") g_lock_every = (unsigned)std::strtoul(next(), nullptr, 0);
        else if (a == "--prof-rip-gx") g_rip_gx = true;
        else if (a == "--prof-rip-instr") g_rip_instr = (unsigned)std::strtoul(next(), nullptr, 0);
        else if (a == "--prof-rip-area") g_rip_area = (int)std::strtol(next(), nullptr, 0);
        else if (a == "--prof-rip-from") g_rip_from = (unsigned)std::strtoul(next(), nullptr, 0);
#endif
        else if (a == "--gx-no-tiles") gx_no_tiles = 1;
        else if (a == "--no-collide") nsmbw_opt_collide = 0;      /* the game's own loop over every pair (wii_collide.h, A/B) */
        else if (a == "--dof") nsmbw_opt_dof = (int)std::strtol(next(), nullptr, 0);        /* 1: the blurred scenery of world 2, wrong on the PICA (nsmbw_hle.cpp) */
        else if (a == "--drawskip") nsmbw_opt_drawskip = (int)std::strtol(next(), nullptr, 0);   /* 0 never, 1 when the game is late, 2 every other picture (wii_drawskip.h) */
        else if (a == "--gx-no-vcache") wii_gx_opt_vcache = 0;    /* every vertex converted every frame (A/B) */
        else if (a == "--gx-hash-textures") gx_hash_textures = 1;   /* textures checked by their hash every frame, not by reports (A/B) */
        else if (a == "--gx-no-reports") gx_no_reports = 1;   /* no change of RAM is reported: --gx-vc-check must then find changes (tests) */
        else if (a == "--gx-state-check") wii_gx_opt_state_check = 1;   /* every draw: state and plan made from scratch and compared */
        else if (a == "--gx-vc-check") wii_gx_opt_vc_check = 1;   /* vertex cache: every hit converted again and compared */
        else if (a == "--gx-thread") g_gx_thread_opt = 1;
        else if (a == "--ax-thread") g_ax_mode = WII_AX_THREAD;   /* sound mixing on its own thread (wii_axthread.h); default on the 3DS */
        else if (a == "--ax-sync") g_ax_mode = WII_AX_SYNC;
        else if (a == "--ax-late") g_ax_mode = WII_AX_LATE;       /* test: mixed at the last allowed moment */
        else if (a == "--ax-core") g_ax_core = std::atoi(next());
        else if (a == "--dvd-thread") g_dvd_mode = WII_DVD_THREAD;   /* disc reads next to the game (wii_dvdthread.h); default on the 3DS */
        else if (a == "--dvd-sync") g_dvd_mode = WII_DVD_SYNC;       /* the game stands still while a file is read */
        else if (a == "--dvd-late") g_dvd_mode = WII_DVD_LATE;       /* test: same order as --dvd-thread, without a thread */
        else if (a == "--wg-fast") g_wg_fast_opt = 1;
#ifndef __3DS__
        else if (a == "--prof-sample") g_sample_hz = (unsigned)std::strtoul(next(), nullptr, 0);
#endif
        else if (a == "--wav") {               /* all game sound, 32 kHz stereo; private like a RAM dump */
            if (wii_audio_wav_open(next(), WII_AX_RATE)) { std::fprintf(stderr, "cannot write the --wav file\n"); return 1; }
        }
        else if (a == "--no-sound") wii_ax_mix_on = 0;       /* voices advance, nothing is mixed (A/B for speed) */
        else if (a == "--wg-slow") g_wg_fast_opt = 0;
        else if (a == "--wg-gather") g_wg_direct_opt = 0;      /* through the 32-byte gather buffer as before CIA 35 (A/B) */
        else if (a == "--gx-serial") g_gx_thread_opt = 0;
        else if (a == "--gx-dd-idle") g_gx_dd_idle = true;
        else if (a == "--gx-dd-block") g_gx_dd_idle = false;
        else if (a == "--gx-dd-late" && i + 1 < argc) g_gx_late_ns = strtoull(argv[++i], nullptr, 0) * 1000000ull;
        else if (a == "--disc") disc_dir = next();
        else if (a == "--rels") rels_dir = next();
        else if (a == "--saves") saves_dir = next();
        else if (a == "--dump-ram") g_dump_ram = next();
        else if (a == "--press") press = next();
        else if (a == "--press-at") { const char* f = next(); g_stages.push_back({f, next()}); }   /* FILE SCRIPT: from the first read of FILE after the stage before, frames counted from there */
        else if (a == "--stop-after-stages") g_stage_stop = (uint32_t)std::atoi(next());          /* N retraces after the last stage began */
        else if (a == "--stop-at-retrace") g_stop_retrace = (uint32_t)std::strtoul(next(), nullptr, 0);
        else if (a == "--nand") nand_dir = next();
        else if (a == "--deepest-chain") g_deepest_path = next();
        else if (a == "--log-calls-at") { nsmbw_log_calls_at = (uint32_t)std::strtoul(next(), nullptr, 0); nsmbw_log_calls_n = std::strtoull(next(), nullptr, 0); }
        else if (a[0] == '-') { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return 1; }
        else dol_path = argv[i];
    }
#ifndef __3DS__
    setvbuf(stdout, nullptr, _IOLBF, 0);   /* 3DS: main.c gives stdout (SD log) a big buffer */
#endif

#ifndef WII_FLAT_RAM
    uint8_t* mem1 = (uint8_t*)aligned_alloc(64, WII_MEM1_MAP_SIZE);
    uint8_t* mem2 = (uint8_t*)aligned_alloc(64, WII_MEM2_SIZE);
#else
    uint8_t* mem1 = WII_FLAT_PTR(0x80000000u);        /* one block at a fixed address (wii_mem.h) */
    uint8_t* mem2 = mem1 + WII_MEM1_MAP_SIZE;
#ifndef __3DS__
    if (mmap((void*)WII_HOST_BIAS, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0)
            == MAP_FAILED || mprotect(mem1, WII_RAM_SIZE, PROT_READ | PROT_WRITE)) mem1 = nullptr;
#endif                                                /* 3DS: __system_allocateHeaps (main.c) kept it free */
#endif
    if (!mem1 || !mem2) { std::fprintf(stderr, "out of memory for guest RAM\n"); return 1; }
    std::memset(mem1, 0, WII_MEM1_MAP_SIZE);
    std::memset(mem2, 0, WII_MEM2_SIZE);
    wii_mem_init(mem1, mem2);
#ifdef WII_FLAT_RAM
    wii_lc = WII_FLAT_PTR(WII_LC_ALIAS);
    std::memset(wii_lc, 0, WII_LC_SIZE);
#endif
    setup_mark("guest RAM (alloc + clear)");

    WiiDol dol;
    WiiDolError e = wii_boot_load_dol(dol_path, &dol);
    if (e != WII_DOL_OK) { std::fprintf(stderr, "%s: %s\n", dol_path, wii_dol_error_string(e)); return 1; }
    std::printf("loaded %s: %d sections, entry 0x%08X, bss 0x%08X+0x%X\n", dol_path, dol.section_count,
                dol.entry_point, dol.bss_address, dol.bss_size);
    if (dol.entry_point != 0x80004050u)
        std::printf("warning: DOL entry 0x%08X but the recompiled entry is _xstart at 0x80004050\n", dol.entry_point);
    wii_boot_lowmem(game);
    setup_mark("main.dol");

    if (!sig_size) {
#ifdef __3DS__
        wii_dvd_defer_file_checks = 1;   /* one stat() on the SD = 33 ms in Azahar: 1184 files took 39.8 s (wii_dvd.h) */
#endif
        if (!wii_dvd_open(disc_dir, game)) {
            std::fprintf(stderr, "disc: %s\n(make it with: python3 disc_import.py <your extracted data partition>)\n", wii_dvd_error());
            return 1;
        }
        const uint32_t fst = wii_dvd_install();
        if (!fst) { std::fprintf(stderr, "disc: %s\n", wii_dvd_error()); return 1; }
        std::printf("disc %s: %u files, FST %u bytes at 0x%08X, disc revision %u\n", disc_dir, wii_dvd_file_count(),
                    wii_dvd_fst_size(), fst, wii_load_u8(0x80000007u));
        setup_mark("disc index + FST");
        if (!wii_modules_open(rels_dir)) {
            std::fprintf(stderr, "modules: %s\n(make them with: build/rel_prelink rels_layout.txt %s)\n", wii_modules_error(), rels_dir);
            return 1;
        }
        std::printf("modules %s: %u prelinked modules", rels_dir, wii_modules_count());
        for (unsigned i = 0; i < wii_modules_count(); i++)
            std::printf("%s%u @0x%08X", i ? ", " : " (", wii_modules_get(i)->id, wii_modules_get(i)->load_address);
        std::printf(")\n");
        setup_mark("modules");
    }

    if (sig_size) {
        if (!wii_translate(sig_addr, sig_size)) { std::fprintf(stderr, "--sig range not in guest RAM\n"); return 1; }
        std::printf("sig 0x%08X size 0x%X fnv 0x%08X\n", sig_addr, sig_size, wii_fnv1a_guest(sig_addr, sig_size));
        return 0;
    }
    int bad_hooks = wii_hooks_verify(stderr);
    if (bad_hooks) { std::fprintf(stderr, "%d HLE hook(s) do not match this DOL, refusing to run\n", bad_hooks); return 1; }
    std::printf("%zu HLE hooks verified against the DOL\n", wii_hook_count());
    setup_mark("hook verification");
    wii_hook_first_call = on_hook_first_call;

    if (!wii_funcs_init_from_mappings(PPCFuncMappings)) { std::fprintf(stderr, "function table alloc failed\n"); return 1; }
    std::printf("%zu recompiled functions\n", wii_funcs_count());
    {   /* wii_sampler.h: function starts straight from the (ascending) mapping table, context field offsets */
        size_t n = 0;
        while (PPCFuncMappings[n].host) n++;
        wii_sampler_init(&PPCFuncMappings[0].guest, sizeof(PPCFuncMapping) / sizeof(size_t), n);
        wii_sampler_layout(offsetof(PPCContext, lr), offsetof(PPCContext, r1));
    }
    setup_mark("function table");

    wii_mmio_load_hook = on_mmio_load;
    wii_mmio_store_hook = on_mmio_store;
    wii_wgpipe_store_hook = on_wgpipe_store;
    wii_fault_hook = on_fault;
    wii_func_missing_hook = on_missing_func;
    wii_sc_hook = on_sc;
    wii_threads_fatal_hook = on_threads_fatal;
    wii_ios_fatal_hook = on_ios_fatal;
    wii_ios_log_hook = on_ios_log;
    wii_irq_fatal_hook = on_irq_fatal;
    wii_ax_sink = wii_audio_push;
#ifndef __3DS__
    sim_start();
#endif
    wii_wpad_fatal_hook = on_wpad_fatal;
#ifdef __3DS__
    /* 3DS heap is 127 MB (3ds/launcher/source/main.c): measured peak per frame 0.5 MB stream (1-1), 21 KB of lists
       in a whole run; overflow stops the run with exit 13, not silently */
    wii_gxfifo_init((size_t)2 << 20, (size_t)1 << 20);
#else
    wii_gxfifo_init((size_t)8 << 20, (size_t)4 << 20);           /* bounded: 8 MB stream, 4 MB display lists per frame */
#endif
    wii_gxfifo_fatal_hook = on_gx_fatal;
    wii_dvd_fatal_hook = on_dvd_fatal;
    nsmbw_module_fatal_hook = on_module_fatal;
    nsmbw_dsp_fatal_hook = on_dsp_fatal;
    wii_gxfifo_stream_consumer = on_gx_stream;
    wii_gxfifo_list_consumer = on_gx_list;
#ifndef __3DS__
    if (g_gx_frame_path) {
        static WiiGxBackend soft_be;
        const int64_t k = g_gx_soft.target;
        const long long before = g_gx_soft.before;
        wii_gx_soft_init(&g_gx_soft, k);
        g_gx_soft.before = before;
        wii_gx_soft_backend(&g_gx_soft, &soft_be);
        wii_launcher_gx_backend = &soft_be;
    }
    if ((g_hz_on || g_gx_null) && !wii_launcher_gx_backend) {
        static WiiGxBackend hz_be;
        hz_be.frame_begin = hz_begin; hz_be.draw = hz_draw; hz_be.copy = hz_copy; hz_be.tex_alloc = hz_tex_alloc;
        hz_be.tex_upload = hz_tex_upload; hz_be.tex_free = hz_tex_free; hz_be.xf_alloc = hz_alloc_v; hz_be.xf_draw = hz_xf_draw;
        hz_be.vc_pool = hz_vc_pool;
        wii_launcher_gx_backend = &hz_be;
    }
#endif
    if (wii_launcher_gx_backend) {
        wii_gx_init(wii_launcher_gx_backend, gx_ram, wii_launcher_gx_tex_budget);
        if (!gx_no_reports) nsmbw_ram_written_hook = wii_gx_touch, wii_dma_store_hook = wii_gx_touch;   /* vertex cache, textures (wii_gx.h) */
        if (!gx_no_tiles) nsmbw_tile_known_hook = wii_gx_tile_known;
        wii_gx_ram_reported = !gx_hash_textures;
        g_gx_on = true;
    }
    if (gx_dump_path) {
        g_gx_dump = std::fopen(gx_dump_path, "wb");
        if (!g_gx_dump) { std::fprintf(stderr, "cannot write %s\n", gx_dump_path); return 1; }
        std::fwrite("WIIGXDMP\0\0\0\1", 1, 12, g_gx_dump);
    }
    if (g_dvd_mode != WII_DVD_SYNC) {
        wii_dvdthread_clock = wii_dvd_clock = prof_clock;
        const int r = wii_dvdthread_start(g_dvd_mode, 2, 0x29);   /* 3DS: core 2, below the sound, above the GX thread; it mostly waits for the SD card */
        std::printf("disc reads: %s\n", r ? "could NOT start a thread, stay on the game's" : g_dvd_mode == WII_DVD_LATE ? "test mode, in the idle loop" : "own thread");
    }
    if (g_ax_mode != WII_AX_SYNC) {
        wii_axthread_clock = prof_clock;
        const int r = wii_axthread_start(g_ax_mode, g_ax_core, g_ax_core == 1 ? 0x19 : 0x28);
        std::printf("sound mixing: %s\n", r ? "could NOT start a thread, stays on the game's" : g_ax_mode == WII_AX_LATE ? "test mode, at the last allowed moment" : "own thread");
#ifdef __3DS__
        std::printf("sound mixing: core %d\n", g_ax_core);
#endif
    }
    if (g_gx_thread_opt && g_gx_on && !g_gx_dump && !GX_HAZARD_ON) {
        wii_gxthread_clock = prof_clock;
        if (wii_gxthread_start(kGxRing, gx_thread_consume, 2) == 0) {
#ifdef __3DS__
            wii_gxfifo_init(WII_GX_BURST, (size_t)1 << 20);      /* the host stream is unused: the ring replaces it */
#else
            wii_gxfifo_init(WII_GX_BURST, (size_t)4 << 20);
#endif
            wii_gxfifo_stream_sink = wii_gxthread_put32;
            wii_gxfifo_frame_hook = wii_gxthread_publish;
            if (g_wg_direct_opt) { wii_gxfifo_ring_reserve = wii_gxthread_reserve; wii_gxfifo_ring_commit = wii_gxthread_commit; }
            nsmbw_gx_send_hook = gx_send; nsmbw_gx_done_hook = gx_done;
            g_gx_threaded = true;
            std::printf("GX thread: on (%s), ring %zu KB; the game waits for it only in GXDrawDone\n",
#ifdef __3DS__
                        "New 3DS core 2",
#else
                        "host pthread",
#endif
                        kGxRing / 1024);
        } else
            std::printf("GX thread: could NOT be started (no core 2 / no memory): GX runs at the retrace, as before\n");
    } else if (g_gx_thread_opt)
        std::printf("GX thread: off (%s): GX runs at the retrace\n", !g_gx_on ? "no GX backend" : "not with --gx-dump / --gx-hazard");
    else
        std::printf("GX thread: off (--gx-serial): GX runs at the retrace\n");
    wii_wg_fast = g_wg_fast_opt && !GX_HAZARD_ON;
    std::printf("GX pipe stores: %s\n", wii_wg_fast ? "fast path (wii_wgpipe.h)" : "hook path (every store through the launcher)");
    wii_wpad_reset();
    if (no_remote) { WiiRemoteInput in; wii_wpad_get_input(0, &in); in.connected = 0; wii_wpad_set_input(0, &in); }
    std::printf("Wii Remote HLE: %s\n", no_remote ? "no remote connected" : "core remote on channel 0, no buttons pressed");
    if (press) {
        char err[200];
        if (no_remote) { std::fprintf(stderr, "--press needs a connected remote (drop --no-remote)\n"); return 1; }
        const int n = wii_input_script_parse(press, err, sizeof err);
        if (n < 0) { std::fprintf(stderr, "--press: %s\n", err); return 1; }
        std::printf("input script: %d entr%s \"%s\" (frames = guest VI retrace count, remote on channel 0)\n", n, n == 1 ? "y" : "ies", press);
    }
    for (const auto& s : g_stages) {
        char err[200];
        if (wii_input_script_parse(s.script, err, sizeof err) < 0) { std::fprintf(stderr, "--press-at %s: %s\n", s.file, err); return 1; }
    }
    if (!g_stages.empty()) {
        char err[200];
        wii_input_script_clear();
        if (press) wii_input_script_parse(press, err, sizeof err);
        nsmbw_dvd_read_hook = stage_file;
        g_stage_t0 = wii_irq_now_ns();
    }
    wii_ios_set_nand(nand_dir);   /* nand_import.py; relative to the working directory */
    if (!wii_isfs_init(saves_dir, 0x00010000u, wii_load_u32(0x80000000u))) {
        std::fprintf(stderr, "cannot create the save folder %s/title/...\n", saves_dir);
        return 1;
    }
    std::printf("saves: %s (title 00010000/%08x)\n", saves_dir, wii_load_u32(0x80000000u));
    setup_mark("GX FIFO, input, NAND, saves");

    g_ctx.r1.u64 = 0x816FFF00u;   /* placeholder; __init_registers loads the real r1/r2/r13 */
    nsmbw_retrace_hook = on_retrace;

#ifdef __3DS__
    /* the caller's thread is the boot fiber (main.c sets __stacksize__); guest_thread never returns */
    guest_thread(nullptr);
    return 0;
#else

    /* Recompiled -O0 code uses big host frames and guest recursion maps to host recursion:
       run the guest on a thread with a large (lazily committed) stack. */
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    g_boot_stack = mmap(nullptr, kBootStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (g_boot_stack == MAP_FAILED) { std::fprintf(stderr, "cannot map the guest thread stack\n"); return 1; }
    madvise(g_boot_stack, kBootStack, MADV_NOHUGEPAGE);
    pthread_attr_setstack(&attr, g_boot_stack, kBootStack);
    pthread_t t;
    if (pthread_create(&t, &attr, guest_thread, nullptr) != 0) { std::fprintf(stderr, "pthread_create failed\n"); return 1; }
    pthread_join(t, nullptr);
    return 0;
#endif
}

#ifndef __3DS__
int main(int argc, char** argv) { return wii_launcher_main(argc, argv); }
#endif
