/*
 * nsmbw_hle.cpp - function-level HLE hooks for New Super Mario Bros. Wii, SMNE01 (US, rev 0) main.dol.
 *
 * Rule: replace whole SDK functions, never emulate hardware registers one by one (3DS has no CPU
 * budget for device models). Each hook says how the function was identified; the size/hash pair
 * makes the launcher refuse a different DOL. New hash: build/launcher/wii_launcher main.dol --sig ADDR SIZE
 */
#include "wii_cx.h"
#include "ppc_recomp_shared.h"
#include "wii_trace.h"
#include "wii_hooks.h"
#include "wii_mem.h"
#include "wii_threads.h"
#include "wii_ios.h"
#include "wii_irq.h"
#include "wii_gxfifo.h"
#include "wii_gx.h"
#include "wii_dsp.h"
#include "wii_ax.h"
#include "wii_axfx.h"
#include "wii_axthread.h"
#include "wii_dvd.h"
#include "wii_dvdthread.h"
#include "wii_modules.h"
#include "wii_input_script.h"
#include "wii_prof.h"
#include "wii_wpad.h"
#include <cstdio>

/* Calls a guest function (callback) from a hook, like `bctrl` would. Arguments go in ctx.r3.. first. */
static void call_guest(PPCContext& __restrict ctx, uint8_t* base, uint32_t addr)
{
    wii_call_guest((PPCFunc*)wii_func_lookup(addr), ctx, base);
}

/* DVD low-level callbacks get the interrupt type in r3. */
enum { DVD_INTTYPE_TC = 1 };   /* transfer complete */

/* __OSInitAudioSystem, called once from OSInit (sub_801AA800).
 * Identified from its register sequence, which matches the RVL SDK function step for step:
 * DSP_CSR(0xCC00500A)=0x8AC then |1 and wait for reset, ARAM DMA 0x01000000/0/0x20 and wait for
 * DSP_CSR bit 0x20, clear 0x800 and wait on 0x400, wait for DSP mailbox bit 0x8000, reset again,
 * and save/restore of the 128 bytes at 0x81000000 around it (arena hi - 128).
 * It only boots the DSP's init ucode. Audio will be HLE'd at the AX/DSP-mailbox level later, so the
 * whole handshake is skipped. Net memory effect of the original: none (it restores 0x81000000). */
WII_HOOK(801AC180, "__OSInitAudioSystem", 0x1D0, 0x2B352794u,
         "skipped: DSP boot handshake, audio is HLE'd at AX level later")
{
    (void)ctx; (void)base;
}

/* __AI_SRC_INIT, only caller AIInit (sub_8019F1F0, between OSDisableInterrupts and OSRestoreInterrupts).
 * Identified from its code (name from the RVL SDK, not from symbols): resets and starts the AI sample
 * counter, spins until AISCNT (0xCD006C08) ticks, times one sample period with OSGetTime for each rate,
 * retries until it falls in the windows AIInit precomputed at r13-20928..-20892, then busy-waits.
 * It returns nothing and stores only to AICR (0xCD006C00) and its own stack frame, and those 10 words are
 * read by no other function (test_nsmbw_hooks.py checks both on main.dol), so skipping it loses no state.
 * AIInit itself stays recompiled (volume/trigger registers, interrupt handler 5, __AID callback slots).
 * The AI interrupts come from the pacer (wii_irq.h), the samples from wii_ax.c. */
WII_HOOK(8019F490, "__AI_SRC_INIT", 0x1CC, 0x1A669AF9u,
         "skipped: AI sample-rate calibration, times a hardware counter")
{
    (void)ctx; (void)base;
}

/* __DSP_boot_task(DSPTaskInfo*), only caller DSPAddTask (sub_801D5810), whose only caller is __AXOutInitDSP
 * (sub_801A1CE0). Identified (names from the RVL SDK, not from symbols): waits for a mail from the DSP
 * (0xCC005004), then sends 0x80F3A001 + the task's iram/dram addresses to the mailbox (0xCC005000), waiting
 * after each word. It writes no guest memory. __AXOutInitDSP then spins until r13-20704 is set, which only
 * the task's init callback (sub_801A1C50) does, called by __DSPHandler (sub_801D5990, interrupt 7) when the
 * DSP answers 0xDCD10000: `task->state = 1; task->init_cb(task)`. HLE does exactly that, synchronously.
 * No ucode runs: no mixing (see wii_dsp.h). */
WII_HOOK(801D5F70, "__DSP_boot_task", 0x18C, 0x9EF9DC74u, "HLE: no DSP; task state RUN + init callback, no audio")
{
    const uint32_t task = ctx.r3.u32;
    if (const uint32_t init = wii_dsp_boot_task(task)) { ctx.r3.u64 = task; call_guest(ctx, base, init); }
}
WII_VERIFY(801D5990, "__DSPHandler", 0x42C, 0x3E69FC6Eu, "__DSP_boot_task HLE mirrors its init-mail path");

/* ---- AX frames (wii_dsp.h) ------------------------------------------------------------------------
 * The AX frame loop, read from the code (names from the RVL SDK, not from symbols):
 *   __AXOutInit 801A1DD0: AIRegisterDMACallback(__AXOutAiCallback 801A1BA0), AIInitDMA of 384-byte blocks,
 *     "DSP ready" r13-20696 = 1, AIStartDMA 8019F180 (its only caller).
 *   __AIDHandler 8019F370 = interrupt 5: acks DSP_CSR, calls the DMA callback r13-20880 under a temp context.
 *   __AXOutAiCallback: ready == 1 -> ready = 0, __AXOutNewFrame 801A1940; else ready = 2, DSPAssertTask;
 *     then the next AIInitDMA.
 *   __AXOutNewFrame: mails 0xBABE0080 + the command list (801A0E60: 2 x 128 bytes at 0x8037BEA0) and spins
 *     on DSPCheckMailToDSP after each, then syncs voices, runs the user frame callback r13-20700 and fills
 *     the next AI block.
 *   resume callback 801A1C60 (task +44, stored by __AXOutInitDSP 801A1CE0): ready == 2 -> NewFrame now,
 *     else ready = 1. On hardware __DSPHandler calls it after the ucode yields at the end of a frame.
 * Only callers of DSPSendMailToDSP / DSPCheckMailToDSP besides __AXOutNewFrame: __DSPHandler and
 * __DSP_exec_task 801D5DC0 (both only reached from DSP interrupt 7, never raised) and __DSP_boot_task
 * (hooked). DSPAssertTask: only caller __AXOutAiCallback. (test_nsmbw_hooks.py checks these.) */
WII_VERIFY(8019F370, "__AIDHandler", 0xA8, 0xC070D228u, "interrupt 5 handler, delivered by the idle loop");
WII_VERIFY(801A1BA0, "__AXOutAiCallback", 0xB0, 0xA1276356u, "ready flag r13-20696 protocol (see above)");
WII_VERIFY(801A1C60, "AX resume callback", 0x54, 0xA5B599AAu, "run before each AI interrupt once a frame is done");
WII_VERIFY(801A1940, "__AXOutNewFrame", 0x260, 0x75A62604u, "mails 0xBABE0080 + command list");
WII_VERIFY(801A1DD0, "__AXOutInit", 0x1F8, 0xDA70A24Au, "384-byte AI DMA blocks, AIStartDMA");
WII_VERIFY(801A1CE0, "__AXOutInitDSP", 0xEC, 0x51990462u, "task callbacks init +40, resume +44, done +48, req +52");
WII_VERIFY(801A0E60, "__AXGetCommandListAddress", 0x30, 0xD6B3871Du, "2 x 128-byte lists at 0x8037BEA0");
WII_VERIFY(801A25C0, "__AXSyncPBs", 0x530, 0x660A6A60u, "PB layout of wii_ax.h; reads back running/volume/address");

void (*nsmbw_dsp_fatal_hook)(const char*);
static void dsp_fatal(const char* why)
{
    if (nsmbw_dsp_fatal_hook) nsmbw_dsp_fatal_hook(why);
    __builtin_trap();
}

/* AIStartDMA: sets AI_DMA_CONTROL bit 15 (0xCC005036). HLE: AI interrupts every 3 ms from now on. */
WII_HOOK(8019F180, "AIStartDMA", 0x14, 0xC388438Bu, "HLE: starts the 3 ms AI interrupt pacer (wii_irq.h)")
{
    (void)ctx; (void)base;
    wii_irq_ai_start();
}

/* DSPCheckMailToDSP: bit 15 of DSP_MAILBOX_IN_H (0xCC005000) = mail not yet read by the DSP. HLE: always read. */
WII_HOOK(801D56E0, "DSPCheckMailToDSP", 0x10, 0x5D861BDAu, "HLE: 0, the stand-in DSP takes every mail at once")
{
    (void)base;
    ctx.r3.u64 = 0;
}

/* DSPSendMailToDSP(mail): writes the high half to 0xCC005000, the low half to 0xCC005002. A complete command
 * list is processed at once (voices advance, loop, end: and mixed by wii_ax.c). */
WII_HOOK(801D5720, "DSPSendMailToDSP", 0x14, 0x7A6601AFu, "HLE: AX command list exchange (wii_dsp.h)")
{
    (void)base;
    const int r = wii_dsp_mail(ctx.r3.u32);
    if (r < 0) {
        char why[96];
        std::snprintf(why, sizeof why, "DSP mail 0x%08X not modelled (only 0xBABExxxx + command list address)", ctx.r3.u32);
        dsp_fatal(why);
    }
    if (r == 1) {                                       /* the "DSP" runs the frame's command list now (wii_ax.h) */
        wii_prof_enter(WII_PROF_AX);
        const int ax = wii_axthread_submit(wii_dsp_cmdlist_addr(), wii_dsp_cmdlist_size());   /* now, or on its own thread */
        wii_prof_leave();
        if (ax < 0) dsp_fatal(wii_axthread_error());
    }
}

/* AXFX reverb callback (801A3880; the name is from its shape, not from symbols): NW4R's FxReverbHi::UpdateBuffer
 * (8026C210, a 3-line wrapper) calls it from the AUX callback of every AX frame, i.e. inside the AI interrupt every
 * 3 ms, with (r3) the 3 AUX buffer pointers L/R/S of 96 s32 samples and (r4) its AXFX state (object + 68). It runs a
 * float reverb (comb/allpass delay lines, 52 fmuls per sample pass) over the 96 samples, in guest code.
 * Measured 2026-12-12: from retrace ~720 (title screen) it is 84% of the AI handler (host SIGPROF sampler over the
 * guest call stack: 26.5% self time of the whole process); in Azahar the AI handler then took longer than the 3 ms
 * tick, AI delivery ate 93% of the CPU and the game stopped drawing (draws/s 0 from retrace 780).
 * HLE: no reverb. Keeps the original's skip path (state word +268 != 0: clear bit 1, return), otherwise zeroes the
 * 3 buffers = the effect returns silence. The original writes only its stack frame, its state and memory reached
 * through its two arguments (test_nsmbw_hooks.py checks the instruction words), so no game-visible state is lost.
 * Sound is played since 2026-12-20, so scenes that use this effect sound drier than on the Wii (a C port is possible). */
WII_HOOK(801A3880, "AXFXReverbHiExpCallback", 0x524, 0x7076A557u, "HLE: no reverb, the 3 AUX buffers return silence")
{
    (void)base;
    wii_axfx_reverb_off(ctx.r3.u32, ctx.r4.u32);
}

/* AXFX delay callback (801A5C10, name from its shape: 3 delay lines with feedback, low-pass, output and send gains,
 * state words at the offsets listed in wii_axfx.c). Same caller pattern as the reverb. Measured 2026-12-20 (title
 * screen, Azahar): about half of the AI handler once every 3 ms tick is delivered. Native version, bit for bit. */
extern "C" PPC_FUNC(__imp__sub_801A5C10);     /* the recompiled original */
WII_HOOK(801A5C10, "AXFXDelayCallback", 0x278, 0xFC2B1F80u, "native C version of the echo effect (same result bit for bit)")
{
    if (!wii_axfx_delay(ctx.r3.u32, ctx.r4.u32)) wii_call_guest(__imp__sub_801A5C10, ctx, base);
}

/* __AXSyncPBs (801A2B10, name from its work: walks the 32 priority lists of voices, sums their DSP cycles, copies the
 * changed parts of each parameter block to/from the DSP's table, drops voices over the budget). Once per AX frame.
 * Native version of it and of its two helpers 801A25C0 and 801A2450 (checked by the launcher: their code is part of it). */
WII_VERIFY(801A2450, "__AXDepopAdd", 0x15C, 0x86EEBF9Fu, "replaced inside 801A2B10");
WII_HOOK(801A2B10, "__AXSyncPBs", 0x310, 0xEA43FCD0u, "native C version (same memory result)")
{
    (void)base;
    wii_ax_sync_voices(ctx.r3.u32, ctx.r13.u32);
}

/* DSPAssertTask(task): asks the DSP task manager to (re)run task at the next yield; returns task, or 0 if a
 * higher-priority task runs. One task exists here, so it always succeeds. */
WII_HOOK(801D5880, "DSPAssertTask", 0xBC, 0xD3B5A031u, "HLE: the task's resume callback runs before the next AI interrupt")
{
    (void)base;
    if (wii_dsp_assert_task(ctx.r3.u32) < 0) {
        char why[80];
        std::snprintf(why, sizeof why, "DSPAssertTask(0x%08X): not the booted AX task", ctx.r3.u32);
        dsp_fatal(why);
    }
}

/* RealMode(func): clrlwi r3,r3,2; mtsrr0 r3; mfmsr; clear IR/DR; mtsrr1; rfi  - runs func with
 * translation off. Only caller: __OSInitMemoryProtection (sub_801B2BE0, 7 calls), and every target
 * (ConfigMEM1_24MB etc., e.g. 0x801B2740) only writes DBAT/IBAT registers and rfi's back to LR.
 * The runtime's memory map is fixed in software (wii_mem.h), so BAT setup has no effect: skip. */
WII_HOOK(801B2BC0, "RealMode", 0x1C, 0x93108CBFu,
         "skipped: BAT setup in real mode, memory map is fixed in software")
{
    (void)ctx; (void)base;
}

/* DVDLowReadDiskBca(void* buf, DVDLowCallback cb) -> BOOL
 * Identified: takes a DVD context (debug strings "(newContext) ..."), then IOS_IoctlAsync on the
 * /dev/di fd with ioctl 0xDA, 32-byte input, 64-byte output = buf (r3), callback stored = r4.
 * 0xDA is ReadDiskBca in Dolphin's DI ioctl list (from memory); 64 bytes is the BCA size.
 * Called from main (sub_801D0CF0), which then spins until the callback sets a flag: NSMBW's BCA
 * anti-piracy check. A retail disc's BCA is zero except a 1 in the word at 0x30 (Dolphin returns the
 * same, from memory). Completes synchronously: the caller clears its flag before the call. */
WII_HOOK(801D2C20, "DVDLowReadDiskBca", 0x16C, 0x00A8660Du,
         "BCA = zeros + 1 at 0x30, callback(TC) called synchronously")
{
    const uint32_t buf = ctx.r3.u32, cb = ctx.r4.u32;
    for (uint32_t i = 0; i < 64; i += 4) wii_store_u32(buf + i, 0);
    wii_store_u32(buf + 0x30, 1);
    if (cb) {
        ctx.r3.u64 = DVD_INTTYPE_TC;
        ctx.r4.u64 = 0;              /* DVDCommandBlock* / context: low callbacks take only the type */
        call_guest(ctx, base, cb);
    }
    ctx.r3.u64 = 1;                  /* TRUE: request accepted */
}

/* ---- DVD file reads from private_disc/ (see wii_dvd.h) --------------------------------------------
 * Identified from the code (names from the RVL SDK, not from symbols):
 *  - DVDReadAsyncPrio 801CAA30 / DVDReadPrio 801CAB20: their OSPanic strings "DVDReadAsync(): specified area
 *    is out of the file" / "DVDRead(): ..." (0x80341648 / 0x8034167C). Both call 801CECC0 with
 *    (&fileInfo->cb, addr, length, fileInfo->startAddr + (offset >> 2), callback, prio). DVDReadPrio then
 *    returns transferredSize (+32) when state (+12) is 0, -1 for state -1, -3 for state 10, else sleeps on
 *    the queue r13-19848 and checks again.
 *  - DVDFastOpen 801CA990: startAddr (+48) = FST entry offset >> shift (r13-19752), length (+52) = size.
 *    DVDInit 801CAD30 sets that shift to 0, so startAddr is the FST's word offset: byte offset = 4 * r6.
 *  - __DVDFSInit 801CA650: FST = *(0x80000038), entries = FST[0].size, strings after them (wii_dvd_install).
 *  - 801CECC0 = DVDReadAbsAsyncPrio(block, addr, length, offset, cb, prio): stores command 1 (+8), addr (+24),
 *    length (+20), offset (+16), transferredSize 0 (+32), callback (+40), state = 2 (waiting), pushes the
 *    block with __DVDPushWaitingQueue 801CFAB0 and starts the state machine (IOS /dev/di). Only callers:
 *    the two above and 801AE840 (8 calls; not reached).
 * HLE: same stores, then the read. Two ways (wii_dvdthread.h):
 *  - with a disc thread (default on the 3DS): state = 1 (busy), return TRUE; the game goes on, DVDReadPrio sleeps on its
 *    queue. The idle loop (WiiIdleHook) takes the finished read and does what the DVD interrupt does: transferredSize =
 *    length, state = 0 (end), callback(length, block) with the scheduler disabled.
 *  - without (WII_DVD_SYNC, default on the PC): the bytes are copied now and the callback runs before the call returns
 *    (APPROXIMATION: a caller that arms its "done" flag only after DVDReadAsync would miss it).
 * DVDCancelAsync 801CF060 (from DVDCancel 801CF3D0, which DVDClose 801CAA00 calls, and the sound library's file stream): only a
 * read still open on the disc thread is ours, everything else runs the original. */
void (*nsmbw_dvd_read_hook)(const char* path, uint32_t retrace);   /* launcher --press-at */
static unsigned g_dvd_logged;
static void dvd_fatal(const char* why) { if (wii_dvd_fatal_hook) wii_dvd_fatal_hook(why); __builtin_trap(); }
/* The data cache functions. Host memory is coherent, so there is nothing to flush; but on a Wii the GPU sees what the CPU
 * wrote only after one of these, so they tell exactly when data the GPU reads has changed (wii_gx.h vertex cache).
 * The registers are left as the original loops leave them. */
void (*nsmbw_ram_written_hook)(uint32_t addr, uint32_t len);
static inline void dc_range(PPCContext& ctx)
{
    const uint32_t a = ctx.r3.u32, n = ctx.r4.u32;
    if (!n) return;
    const uint32_t lines = (n + (a & 31) + 31) >> 5;
    if (nsmbw_ram_written_hook) nsmbw_ram_written_hook(a & ~31u, lines << 5);
    ctx.r5.u64 = a & 31; ctx.r4.u64 = lines; ctx.r3.u64 = (uint32_t)(a + (lines << 5)); ctx.ctr.u64 = 0;
}
WII_HOOK(801AC440, "DCInvalidateRange", 0x2C, 0x64F37B6Eu, "HLE: nothing to do on the host; reports the range as changed") { (void)base; dc_range(ctx); }
WII_HOOK(801AC470, "DCFlushRange", 0x30, 0xA4DA64AFu, "HLE: nothing to do on the host; reports the range as changed") { (void)base; dc_range(ctx); }
WII_HOOK(801AC4A0, "DCStoreRange", 0x30, 0x27A89AEFu, "HLE: nothing to do on the host; reports the range as changed") { (void)base; dc_range(ctx); }
WII_HOOK(801AC4D0, "DCFlushRangeNoSync", 0x2C, 0x4811E0A1u, "HLE: nothing to do on the host; reports the range as changed") { (void)base; dc_range(ctx); }
WII_HOOK(801AC500, "DCStoreRangeNoSync", 0x2C, 0xBD31CE61u, "HLE: nothing to do on the host; reports the range as changed") { (void)base; dc_range(ctx); }
/* The tile sheets of a level (four of 1024 x 256 texels, one texture) are unpacked straight into the texture's memory and nobody calls
 * one of the functions above: on a Wii the data leaves the CPU's cache by itself long before the picture is shown. The texture cache here
 * went on with the old tiles until its safety check found out, 256 - 400 frames into the level, and made 4 MB of texels anew in the middle
 * of the game (found 2026-12-23 with the log line "GX textures changed without a report"). r3 source, r4 destination, r5 bytes, r6 packed. */
extern "C" PPC_FUNC(__imp__sub_800DF3B0);     /* the recompiled original */
static uint32_t g_tile_scene;                /* counts these: the coins' pictures below belong to one level */
WII_HOOK(800DF3B0, "tile sheet: LZ or copy", 0x10, 0xA6C753C4u, "the original; then the range is reported as changed")
{
    const uint32_t dst = ctx.r4.u32, n = ctx.r6.u32 ? wii_cx_size(PPC_LOAD_U32(ctx.r3.u32), PPC_LOAD_U32(ctx.r3.u32 + 4)) : ctx.r5.u32;
    wii_call_guest(__imp__sub_800DF3B0, ctx, base);
    g_tile_scene++;
    if (n && nsmbw_ram_written_hook) nsmbw_ram_written_hook(dst & ~31u, ((dst & 31u) + n + 31u) & ~31u);
}
/* Moving tiles (wii_gx_tiles.h): coins and ? blocks. The game draws a 32 x 32 quad for each of them beside the picture and copies it into the
 * middle of the tile sheet; the coins on it are a 3D model rendered twice a frame (two kinds), about 50 draws each. Both are told to the GX
 * thread through BP registers without a meaning on the GX (0x70..0x74), in order with the draws. The model turns by a counter 0..63 (the
 * s16 at r13-22526 = counter * 1024), so there are 64 pictures of it: each is rendered once, kept by the GX thread and not rendered again. As a
 * safety net each is made anew after 16 to 31 turns (its light might change), and after a level's sheets have been unpacked. */
int (*nsmbw_tile_known_hook)(uint32_t name);     /* wii_gx_tile_known; NULL: tiles and coins as the game draws them */
unsigned long long nsmbw_coins_drawn, nsmbw_coins_kept, nsmbw_tiles_put;
static inline void gx_bp(uint8_t* base, uint32_t reg, uint32_t v) { PPC_STORE_U8(0xCC008000u, 0x61); PPC_STORE_U32(0xCC008000u, reg << 24 | (v & 0xFFFFFFu)); }
extern "C" PPC_FUNC(__imp__sub_8010AD00);
WII_HOOK(8010AD00, "tile into the sheet", 0x1EC, 0x5A3A2DF1u, "HLE: the GX thread puts the texels into the sheet (wii_gx_tiles.h)")
{
    if (!nsmbw_tile_known_hook) { wii_call_guest(__imp__sub_8010AD00, ctx, base); return; }
    const uint32_t from = ctx.r5.u32 + (ctx.r6.u32 << 11);         /* the picture of this step: 32 x 32 texels of 16 bits */
    gx_bp(base, 0x70, (ctx.r3.u32 & 0x3FFFFFFFu) >> 5); gx_bp(base, 0x71, (from & 0x3FFFFFFFu) >> 5);
    gx_bp(base, 0x72, ctx.r4.u32 & 1023u);
    nsmbw_tiles_put++;
}
extern "C" PPC_FUNC(__imp__sub_8008AC60);
WII_HOOK(8008AC60, "coin model into a picture", 0x2AC, 0xFD5CD3D9u, "HLE: the original once per position of the turn, then the kept texels (wii_gx_tiles.h)")
{
    static uint32_t made[WII_GX_TILE_KINDS][WII_GX_TILE_STEPS], now;       /* the call that rendered it last */
    const uint32_t kind = PPC_LOAD_U32(ctx.r3.u32 + 36), step = PPC_LOAD_U16(ctx.r13.u32 - 22526u) >> 10;
    if (!nsmbw_tile_known_hook || kind >= WII_GX_TILE_KINDS) { wii_call_guest(__imp__sub_8008AC60, ctx, base); return; }
    const uint32_t name = ((g_tile_scene << 7 | kind << 6 | step) & WII_GX_TILE_NAME), to = PPC_LOAD_U32(ctx.r3.u32 + 20) + 32;
    now++;
    const int kept = nsmbw_tile_known_hook(name) && now - made[kind][step] < 2u * WII_GX_TILE_STEPS * (16u + (step * 7u & 15u));     /* two calls a frame */
    gx_bp(base, 0x73, (to & 0x3FFFFFFFu) >> 5); gx_bp(base, 0x74, kept ? name : name | WII_GX_TILE_DRAWN);
    if (kept) { nsmbw_coins_kept++; return; }
    made[kind][step] = now; nsmbw_coins_drawn++;
    wii_call_guest(__imp__sub_8008AC60, ctx, base);
}

/* ---- Work the 2DS has no time for (2026-12-23) -------------------------------------------------------
 * Collision: wii_collide.h. Pictures: wii_drawskip.h decides when a picture begins whether the drawing of it is left out;
 * BP 0x75 tells the GX thread, which then shows the picture before once more. Everything else of the loop runs as always. */
#include "wii_collide.h"
#include "wii_drawskip.h"
int nsmbw_opt_collide = 1, nsmbw_opt_drawskip;       /* drawskip 1: when late; 2: every other picture (tests); the 3DS sets 1 */
unsigned long long nsmbw_pairs_hit;
WiiDrawSkip nsmbw_drawskip;
static bool g_leave_out;
extern "C" PPC_FUNC(__imp__sub_8008C9E0);
extern "C" PPC_FUNC(__imp__sub_8008C6E0);
WII_HOOK(8008C9E0, "collision: every pair", 0x64, 0xEE2A8D23u, "native tests, the original 8008C6E0 for a pair that may touch (wii_collide.h)")
{
    if (!nsmbw_opt_collide) { wii_call_guest(__imp__sub_8008C9E0, ctx, base); return; }
    const uint32_t sp = ctx.r1.u32;
    PPC_STORE_U32(sp - 16, sp); ctx.r1.u64 = sp - 16;    /* the original's stack frame: what is called finds the same stack */
    wii_collide_all(base, PPC_LOAD_U32(ctx.r13.u32 - 22560u), [&](uint32_t a, uint32_t b) {
        ctx.r3.u64 = a; ctx.r4.u64 = b; ctx.r5.u64 = 1; nsmbw_pairs_hit++;
        wii_call_guest(__imp__sub_8008C6E0, ctx, base);
    });
    ctx.r1.u64 = sp;
}
extern "C" PPC_FUNC(__imp__sub_800E46E0);
/* The start of a picture (EGG display 802BB660): shows the one before (GXCopyDisp) and waits for the retrace. Only after it is it known how
 * late this one is, and only then does the GX thread have a new picture to leave out. Nothing has been drawn yet. */
WII_HOOK(800E46E0, "begin of a picture", 0x48, 0x12ECC5A8u, "original; then the drawing is left out if the game is late (wii_drawskip.h)")
{
    wii_call_guest(__imp__sub_800E46E0, ctx, base);
    g_leave_out = false;
    if (!nsmbw_opt_drawskip) return;
    const uint64_t due = wii_irq_vi.next_ns - wii_irq_vi.period_ns;           /* of the retrace it has waited for */
    g_leave_out = wii_drawskip(&nsmbw_drawskip, wii_load_u32(ctx.r13.u32 - 19988u), g_tile_scene,
                               (int64_t)(wii_irq_now_ns() - due), wii_irq_vi.period_ns, nsmbw_opt_drawskip == 2);
    if (g_leave_out) gx_bp(base, 0x75, 1);
}
/* The start value of the game's random numbers: a hash of OSGetTime and the remotes' state. Runs that are compared (--lockstep) may look at the
 * clock a different number of times (with and without the drawing) and got other random numbers: there it is always the same. */
extern "C" PPC_FUNC(__imp__sub_800D9760);
WII_HOOK(800D9760, "random start value", 0xF8, 0x448EA3E5u, "original; the same value every time with --lockstep")
{
    wii_call_guest(__imp__sub_800D9760, ctx, base);
    if (wii_irq_virtual_ns) ctx.r3.u64 = 0x12345679u;
}
extern "C" PPC_FUNC(__imp__sub_800B64E0);
WII_HOOK(800B64E0, "draw the scene", 0x34, 0x98F45BCDu, "the original, unless this picture is left out")
{
    if (!g_leave_out) wii_call_guest(__imp__sub_800B64E0, ctx, base);
}
/* EGG's depth of field (arg r4: 0 make it, 1 draw it, 2 give its picture back): worlds 2 (desert), coast, water, fire and castle files
 * (dof/SabakuDepth.bdof ...) blur the scenery behind the level by its depth. It copies the depth buffer into a texture and looks its values up in
 * a table (an indirect texture); the PICA has no such thing and wii_gx.c took one value for the whole picture: a white veil over all of the
 * scenery. Nobody saw it because the copies found no memory on the 3DS (up to CIA 44). It is left out: the scenery is sharp. 2-1 saves four copies as
 * large as the screen, five drawings and 2 MB of VRAM. --dof 1 draws it (wrong). */
int nsmbw_opt_dof;
extern "C" PPC_FUNC(__imp__sub_802C3CB0);
WII_HOOK(802C3CB0, "EGG depth of field", 0xcc, 0xC11E3E07u, "left out")
{
    if (nsmbw_opt_dof) wii_call_guest(__imp__sub_802C3CB0, ctx, base);
}
WII_HOOK(801CECC0, "DVDReadAbsAsyncPrio", 0xE4, 0xF057604Du, "HLE: read from private_disc (own thread or now), callback(length)")
{
    const uint32_t block = ctx.r3.u32, addr = ctx.r4.u32, len = ctx.r5.u32, off = ctx.r6.u32, cb = ctx.r7.u32;
    wii_store_u32(block + 8, 1);
    wii_store_u32(block + 24, addr);
    wii_store_u32(block + 20, len);
    wii_store_u32(block + 16, off);
    wii_store_u32(block + 32, 0);
    wii_store_u32(block + 40, cb);
    const bool later = wii_dvdthread_mode() != WII_DVD_SYNC;
    if (!later) {
        wii_prof_enter(WII_PROF_DVD);
        const int dvd_ok = wii_dvd_read((uint64_t)off * 4, addr, len);
        wii_prof_leave();
        if (!dvd_ok) dvd_fatal(wii_dvd_error());
        if (nsmbw_ram_written_hook) nsmbw_ram_written_hook(addr, len);
    }
    {   /* every read of a different file than the last logged one; repeats (stream refills) only among the first 200 */
        static const char* last_path;
        const char* p = wii_dvd_path_at((uint64_t)off * 4);
        if (nsmbw_dvd_read_hook && p) nsmbw_dvd_read_hook(p, wii_load_u32(ctx.r13.u32 - 19988));
        if (g_dvd_logged < 200 || p != last_path) {
            std::printf("       dvd read %-32s disc 0x%09llX len 0x%06X -> 0x%08X cb 0x%08X retrace %u\n", p ? p : "?",
                        (unsigned long long)off * 4, len, addr, cb, wii_load_u32(ctx.r13.u32 - 19988));
            if (++g_dvd_logged == 200) std::printf("       dvd: from now on only reads of a different file are logged\n");
            last_path = p;
        }
    }
    if (later) {
        wii_store_u32(block + 12, 1);                   /* DVD_STATE_BUSY */
        const WiiDvdJob j = { (uint64_t)off * 4, addr, len, block, cb, ctx.r8.s32, 0 };
        if (wii_dvdthread_submit(&j)) dvd_fatal("more disc reads open at once than WII_DVD_JOBS");
        ctx.r3.u64 = 1;
        return;
    }
    wii_store_u32(block + 32, len);
    wii_store_u32(block + 12, 0);                       /* DVD_STATE_END */
    if (cb) { ctx.r3.u64 = len; ctx.r4.u64 = block; call_guest(ctx, base, cb); }
    ctx.r3.u64 = 1;
}
extern "C" PPC_FUNC(__imp__sub_801CF060);     /* the recompiled original */
/* Original for a command that waits or runs: state = 10 (cancelled), callback(-3, block), cancel callback(0, block), TRUE. */
WII_HOOK(801CF060, "DVDCancelAsync", 0x364, 0xF7FA066Du, "a read open on the disc thread: dropped here; else the original")
{
    const uint32_t block = ctx.r3.u32, cancel_cb = ctx.r4.u32;
    WiiDvdJob j;
    if (!wii_dvdthread_cancel(block, &j)) { wii_call_guest(__imp__sub_801CF060, ctx, base); return; }
    std::printf("       dvd read of block 0x%08X cancelled by the game\n", block);
    if (nsmbw_ram_written_hook) nsmbw_ram_written_hook(j.addr, j.len);      /* may be partly there */
    wii_store_u32(block + 12, 10);                      /* DVD_STATE_CANCELED */
    if (j.cb) { ctx.r3.s64 = -3; ctx.r4.u64 = block; call_guest(ctx, base, j.cb); }
    if (cancel_cb) { ctx.r3.u64 = 0; ctx.r4.u64 = block; call_guest(ctx, base, cancel_cb); }
    ctx.r3.u64 = 1;
}
WII_VERIFY(801CF3D0, "DVDCancel", 0xD8, 0x5351BCACu, "calls DVDCancelAsync, returns at once when state is 10");
/* __DVDPushWaitingQueue(prio, block): with reads served above, any block arriving here is another DVD command
 * (e.g. 801CEDB0 pushes command 14, a 32-byte inquiry). None is implemented: stop and name it. */
WII_HOOK(801CFAB0, "__DVDPushWaitingQueue", 0x68, 0x35901E50u, "stops the run: DVD command other than read")
{
    (void)base;
    char why[160];
    std::snprintf(why, sizeof why, "DVD command %u (block 0x%08X, prio %u) not implemented: only reads (DVDReadAbsAsyncPrio) are",
                  wii_load_u32(ctx.r4.u32 + 8), ctx.r4.u32, ctx.r3.u32);
    if (wii_dvd_fatal_hook) wii_dvd_fatal_hook(why);
    __builtin_trap();
}
WII_VERIFY(801CAA30, "DVDReadAsyncPrio", 0xD0, 0xDA5E907Eu, "calls DVDReadAbsAsyncPrio with startAddr + offset/4");
WII_VERIFY(801CAB20, "DVDReadPrio", 0x128, 0xA1752534u, "returns transferredSize once state is 0 (set by the HLE)");
WII_VERIFY(801CA990, "DVDFastOpen", 0x68, 0xF6DB51B4u, "startAddr = FST offset >> shift");
WII_VERIFY(801CAD30, "DVDInit", 0x154, 0x3E265968u, "sets the FST offset shift to 0");
WII_VERIFY(801CA650, "__DVDFSInit", 0x30, 0xFDF3FDF6u, "reads the FST pointer at 0x80000038 (wii_dvd_install)");

/* ---- REL modules (see wii_modules.h, HANDOFF.md item 3) -------------------------------------------------
 * Identified from the code:
 *  - 801B1F20 = OSLink(module, bss): li r5,0; b 801B1C30. 801B1F30 = OSLinkFixed: returns 0 unless version (+28)
 *    is 3, else li r5,1; b 801B1C30. 801B1C30 is the common body (described in HANDOFF item 3); nothing else
 *    branches to it (test_nsmbw_hooks.py).
 *  - 801B2190 = OSUnlink(module): unlinks from the queue at 0x800030C8/CC, undoes every module's relocations
 *    against it (801B1F50), turns the offsets back into relative ones.
 *  - Only caller of OSLink/OSLinkFixed: the game's loader 801605B0 (DynamicModuleControl link), which then
 *    calls the prolog through header+52. Only caller of OSUnlink: 80160800 (DynamicModuleControl unlink) (test_nsmbw_hooks.py).
 * HLE: wii_modules_link installs the prelinked image in module RAM and rewrites the header with module RAM
 * addresses, so the loader calls the RECOMPILED prolog. Stops on anything unexpected (unknown module, the
 * game's decoded bytes differ from private_rels/<id>.rel, relinking). OSUnlink stops: never seen yet, and
 * a relink after it would reinstall the image (not implemented). */
void (*nsmbw_module_fatal_hook)(const char*);
static void module_link(PPCContext& ctx, int fixed)
{
    const uint32_t hdr = ctx.r3.u32, bss = ctx.r4.u32;
    const char* why = wii_modules_link(hdr, bss, fixed);
    if (why) {
        if (nsmbw_module_fatal_hook) nsmbw_module_fatal_hook(why);
        __builtin_trap();
    }
    const WiiModuleInfo* m = wii_modules_find(wii_load_u32(hdr));
    std::printf("       module %u linked (%s): game buffer 0x%08X = %u.rel (%u bytes identical), bss 0x%08X; "
                "recompiled image 0x%08X+0x%X, prolog 0x%08X\n", m->id, fixed ? "OSLinkFixed" : "OSLink", hdr, m->id,
                m->rel_size, bss, m->load_address, m->image_size, m->prolog);
    ctx.r3.u64 = 1;
}
WII_HOOK(801B1F20, "OSLink", 0x8, 0xAFC89B16u, "HLE: prelinked module in module RAM, header rewritten to point there")
{
    (void)base;
    module_link(ctx, 0);
}
WII_HOOK(801B1F30, "OSLinkFixed", 0x1C, 0xE4FE69DCu, "HLE: prelinked module in module RAM, header rewritten to point there")
{
    (void)base;
    if (wii_load_u32(ctx.r3.u32 + 28) != 3) { ctx.r3.u64 = 0; return; }   /* as the SDK: only version 3 */
    module_link(ctx, 1);
}
WII_HOOK(801B2190, "OSUnlink", 0x1D4, 0x93980B29u, "stops the run: unlinking a module is not implemented")
{
    (void)base;
    char why[128];
    std::snprintf(why, sizeof why, "OSUnlink of module %u (header 0x%08X) not implemented", wii_load_u32(ctx.r3.u32), ctx.r3.u32);
    if (nsmbw_module_fatal_hook) nsmbw_module_fatal_hook(why);
    __builtin_trap();
}
WII_VERIFY(801B1C30, "OSLink body", 0x2E8, 0xA370A5B8u, "replaced through its only two entry points (wii_modules_link)");
WII_VERIFY(801605B0, "DynamicModuleControl link", 0x250, 0x789CCFA6u, "calls OSLink/OSLinkFixed, then the prolog at header+52");

/* OSSaveContext(OSContext*) -> 0, and 1 when resumed. Identified: stmw r13,52(r3); GQR1-7 -> 424..;
 * CR->128, LR->132 and SRR0, MSR->SRR1, CTR, XER, r1->4, r2->8, 1->gpr[3]; li r3,0; blr.
 * Only caller: SelectThread (sub_801B4EA0). See wii_threads.h for the fiber model. */
WII_HOOK(801ACDB0, "OSSaveContext", 0x80, 0xAE1260C1u, "guest thread context -> host fiber binding")
{
    (void)base;
    wii_os_save_context(ctx, ctx.r3.u32);
}

/* OSLoadContext(OSContext*): restores every register and rfi's to SRR0 (trapped by the recompiler).
 * Callers: SelectThread (thread switch, supported) and the exception/interrupt return paths in
 * sub_801AB760, sub_801AD8A0, sub_801B1610 (not reached yet; wii_threads stops on exception contexts). */
WII_HOOK(801ACE30, "OSLoadContext", 0xDC, 0x84667874u, "switch to the guest thread's host fiber")
{
    wii_os_load_context(ctx, base, ctx.r3.u32);
}

/* ---- IOS client functions (see wii_ios.h) -------------------------------------------------------
 * Identified: contiguous block 0x80224B50..0x80225A7C in the SDK's order; each allocates a request
 * block and stores the IPC command number in word 0 (1 open, 2 close, 3 read, 4 write, 5 seek,
 * 6 ioctl, 7 ioctlv); the Async variant also stores callback/userdata at +32/+36.
 * IOS_IoctlvReboot (0x80225A80) is not hooked. */
static void ios_hook(PPCContext& __restrict ctx, uint8_t* base, int cmd, int async)
{
    const uint32_t a[8] = { ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32, ctx.r9.u32, ctx.r10.u32 };
    WiiIosResult res;
    if (!wii_ios_call(cmd, async, a, &res)) __builtin_trap();   /* fatal hook normally ends the run */
    if (res.callback) {
        ctx.r3.u64 = res.cb_result;
        ctx.r4.u64 = res.cb_arg;
        call_guest(ctx, base, res.callback);
    }
    ctx.r3.u64 = res.r3;
}
#define IOS_HOOK(ADDR, NAME, SIZE, FNV, CMD, ASYNC) \
    WII_HOOK(ADDR, NAME, SIZE, FNV, "IOS HLE (wii_ios.c)") { ios_hook(ctx, base, CMD, ASYNC); }

IOS_HOOK(80224B50, "IOS_OpenAsync", 0x11C, 0xEE67E6A9u, WII_IOS_OPEN, 1)
IOS_HOOK(80224C70, "IOS_Open", 0x124, 0x1EFD4924u, WII_IOS_OPEN, 0)
IOS_HOOK(80224DA0, "IOS_CloseAsync", 0xC0, 0x11EA3FB7u, WII_IOS_CLOSE, 1)
IOS_HOOK(80224E60, "IOS_Close", 0xA8, 0x0D1B3EB4u, WII_IOS_CLOSE, 0)
IOS_HOOK(80224F10, "IOS_ReadAsync", 0x100, 0x816E7D92u, WII_IOS_READ, 1)
IOS_HOOK(80225010, "IOS_Read", 0x108, 0xFAF8CF4Du, WII_IOS_READ, 0)
IOS_HOOK(80225120, "IOS_WriteAsync", 0x100, 0x5B5CCCD8u, WII_IOS_WRITE, 1)
IOS_HOOK(80225220, "IOS_Write", 0x108, 0xE7C1FCCFu, WII_IOS_WRITE, 0)
IOS_HOOK(80225330, "IOS_SeekAsync", 0xE0, 0x00A1C56Eu, WII_IOS_SEEK, 1)
IOS_HOOK(80225410, "IOS_Seek", 0xE8, 0x2515F32Eu, WII_IOS_SEEK, 0)
IOS_HOOK(80225500, "IOS_IoctlAsync", 0x138, 0x27BB8AC1u, WII_IOS_IOCTL, 1)
IOS_HOOK(80225640, "IOS_Ioctl", 0x130, 0x39D70F05u, WII_IOS_IOCTL, 0)
IOS_HOOK(802258B0, "IOS_IoctlvAsync", 0xE4, 0x1EF59CC9u, WII_IOS_IOCTLV, 1)
IOS_HOOK(802259A0, "IOS_Ioctlv", 0xDC, 0xF1E2D3C1u, WII_IOS_IOCTLV, 0)

/* NAND / ISFS: wii_ios.c answers /dev/fs from the save folder (wii_isfs.h) with the request layouts and error numbers
 * read from these SDK functions and tables; verified so a different build is refused, not mis-answered. */
WII_VERIFY(80226940, "ISFS_ReadDir", 0x154, 0x894ADFE2u, "ioctlv 4: {path,64} [+ {count,4} in] -> [names] {count,4}");
WII_VERIFY(80227260, "ISFS_GetUsage", 0x138, 0xB5E65252u, "ioctlv 12: {path,64} -> {blocks,4} {inodes,4}");
WII_VERIFY(802273A0, "ISFS_CreateFile", 0xF4, 0x24A4A773u, "ioctl 9: 76-byte block, path +6, perms +70..72, attr +73");
WII_VERIFY(80226740, "ISFS_CreateDir", 0xF4, 0x305EF51Bu, "ioctl 3: same block as CreateFile");
WII_VERIFY(80226BF0, "ISFS_GetAttr", 0x158, 0xEAA30D18u, "ioctl 6: {path,64} -> 76-byte block (owner +0, group +4, perms, attr)");
WII_VERIFY(80227040, "ISFS_Rename", 0x104, 0xA5C21D60u, "ioctl 8: old path +0, new path +64 (128 bytes)");
WII_VERIFY(80226E90, "ISFS_Delete", 0xD8, 0x7242F3D0u, "ioctl 7: {path,64}");
WII_VERIFY(802275A0, "ISFS_Open", 0xC8, 0x172AF18Du, "IOS_Open(path, mode)");
WII_VERIFY(801DAB90, "nandGetType", 0x2D4, 0x1956A926u, "ReadDir count: 0/-102 directory, -101 file, else the error");
WII_VERIFY(801DB140, "NANDCheck", 0x108, 0xE867840Cu, "GetUsage on the home dir + the table below, quota bits");
WII_VERIFY(801DB080, "NANDCheck system usage", 0xBC, 0xE4696FA8u, "sums GetUsage over 803437B0, -106 counts as 0");
WII_VERIFY(803437B0, "NANDCheck usage path table", 0x28, 0x96A4FB0Du, "pointers to /meta /ticket /title/0001000x /shared2/title");
WII_VERIFY(80343730, "NANDCheck usage path strings", 0x80, 0xCE792CD3u, "/title/00010000 .. /shared2/title");
WII_VERIFY(804296B0, "NANDCheck usage path strings 2", 0x10, 0xA5DD7B3Au, "/meta /ticket");
WII_VERIFY(801DA570, "nandConvertErrorCode", 0x168, 0x08DE4DEEu, "ISFS -> NAND result table 802F6B38");
WII_VERIFY(802F6B38, "ISFS->NAND result table", 0x148, 0x5FD9EE02u, "-106 -> -12 NOEXISTS, -105 -> -6 EXISTS, -101 -> -8");
WII_VERIFY(801D9960, "NANDSafeOpen body", 0x3A8, 0x802424EDu, "/tmp/sys copy: CreateDir, GetAttr, Open, CreateFile, Read/Write/Seek");
WII_VERIFY(801D9D20, "NANDSafeClose body", 0x1D4, 0xF6037FEAu, "Rename temp onto the file; its Delete of the temp dir was not reached (temp was /tmp/sys/<file>)");

/* __OSStartPlayRecord, called from OSInit. Identified: SC init, clears its state words, then runs the state machine
 * sub_801B6D60, whose first step opens /title/00000001/00000002/data/play_rec.dat for writing. It only logs play time
 * for the Wii Menu message board: skipped. */
WII_HOOK(801B7220, "__OSStartPlayRecord", 0x54, 0x916B58CEu, "skipped: Wii Menu play-time log")
{
    (void)ctx; (void)base;
}

/* ---- interrupts (see wii_irq.h) -----------------------------------------------------------------
 * SelectThread (sub_801B4EA0): its idle loop at 0x801B4FF0 (`while (RunQueueBits == 0) {}` after
 * OSEnableInterrupts) carries the mid-asm hook WiiIdleHook (nsmbw.toml). Verified so the address stays right. */
WII_VERIFY(801B4EA0, "SelectThread", 0x22C, 0x6C3A69C3u, "idle loop 0x801B4FF0 has the WiiIdleHook mid-asm hook");
/* OSDisableScheduler / OSEnableScheduler: Reschedule (r13-20352) +1 / -1 under OSDisableInterrupts. */
WII_VERIFY(801B4B70, "OSDisableScheduler", 0x3C, 0xA0337955u, "called around interrupt handlers");
WII_VERIFY(801B4BB0, "OSEnableScheduler", 0x3C, 0xC524A164u, "called around interrupt handlers");
/* OSWakeupThread(queue): moves every thread of the queue to the run queue, sets RunQueueBits/Hint, then SelectThread(0). */
WII_VERIFY(801B5D80, "OSWakeupThread", 0xF8, 0xF9254C3Eu, "called by the VI retrace HLE");

/* Mid-asm hook at the idle loop head, runs every iteration. Waits in real time for the next VI retrace and
 * dispatches the registered handler with the scheduler disabled, like __OSDispatchInterrupt would (without the
 * scheduler lock, OSWakeupThread would run a nested SelectThread inside this idle SelectThread). Volatile guest
 * registers are dead here (the loop follows a call); the whole context is restored anyway. */
/* Calls the guest's handler for one interrupt from the idle loop, as __OSDispatchInterrupt would. */
static void deliver_interrupt(PPCContext& __restrict ctx, uint8_t* base, unsigned irq, uint32_t handler)
{
    const PPCContext saved = ctx;
    call_guest(ctx, base, 0x801B4B70u);                 /* OSDisableScheduler */
    ctx.r3.u64 = irq;
    ctx.r4.u64 = wii_load_u32(0x800000D4u);             /* __OSCurrentContext (handler's OSContext* argument) */
    call_guest(ctx, base, handler);
    call_guest(ctx, base, 0x801B4BB0u);                 /* OSEnableScheduler */
    if (wii_threads_live_ctx() != &ctx && wii_irq_fatal_hook)
        wii_irq_fatal_hook("idle: a thread switch happened inside an interrupt handler");
    ctx = saved;
}

/* Runs a guest callback from the idle loop the way an interrupt handler would call it (scheduler disabled),
 * e.g. the DSP task's resume callback that __DSPHandler would run. */
static void deliver_call(PPCContext& __restrict ctx, uint8_t* base, uint32_t fn, uint32_t r3, uint32_t r4 = 0)
{
    const PPCContext saved = ctx;
    call_guest(ctx, base, 0x801B4B70u);                 /* OSDisableScheduler */
    ctx.r3.u64 = r3; ctx.r4.u64 = r4;
    call_guest(ctx, base, fn);
    call_guest(ctx, base, 0x801B4BB0u);                 /* OSEnableScheduler */
    if (wii_threads_live_ctx() != &ctx && wii_irq_fatal_hook)
        wii_irq_fatal_hook("idle: a thread switch happened inside a DSP / DVD callback");
    ctx = saved;
}

/* What the DVD interrupt does for a finished read. */
static bool dvd_deliver(PPCContext& __restrict ctx, uint8_t* base)
{
    WiiDvdJob j;
    if (!wii_dvdthread_take(&j)) return false;
    if (!j.ok) dvd_fatal(wii_dvdthread_error());
    if (nsmbw_ram_written_hook) nsmbw_ram_written_hook(j.addr, j.len);
    wii_store_u32(j.block + 32, j.len);
    wii_store_u32(j.block + 12, 0);                     /* DVD_STATE_END */
    if (j.cb) { wii_prof_enter(WII_PROF_IRQ_OTHER); deliver_call(ctx, base, j.cb, j.len, j.block); wii_prof_leave(); }
    return true;
}

int (*nsmbw_gx_send_hook)(void);
void (*nsmbw_idle_hook)(int begins);                /* the game's thread starts / ends waiting (3DS: cpu_count.h) */
int (*nsmbw_gx_done_hook)(uint64_t wait_ns);         /* 1: the GX thread has processed what the last send hook sent; waits at most wait_ns */
static bool g_gx_open;                               /* a GXDrawDone sleeps until then */

void WiiIdleHook()
{
    PPCContext& ctx = *wii_threads_live_ctx();
    uint8_t* base = wii_mem1;
    if (g_gx_open && nsmbw_gx_done_hook(0)) { g_gx_open = false; wii_irq_raise(WII_IRQ_PI_PE_FINISH); }
    /* Finished disc reads first, but never two in a row while something else may be due: a chain of short reads must not hold
     * up the retrace. Turbo (no real clock): the read is waited for, so a run does not depend on how fast the PC's disk is. */
    static bool dvd_last;
    if (!dvd_last && wii_dvdthread_open()) {
        if (wii_irq_turbo) wii_dvdthread_wait(UINT64_MAX);
        if (dvd_deliver(ctx, base)) { dvd_last = true; return; }
    }
    dvd_last = false;
    uint64_t wait;
    WiiPacer* fire;
    wii_irq_vi_hold = g_gx_open;
    const unsigned irq = (unsigned)wii_irq_next(wii_irq_now_ns(), &wait, &fire);   /* VI, AI tick or a one-shot */
    const uint32_t handler = wii_load_u32(WII_IRQ_HANDLERS + 4 * irq);
    if (!handler) {
        if (wii_irq_fatal_hook) wii_irq_fatal_hook(irq == WII_IRQ_PI_VI
            ? "idle: no runnable guest thread and no VI handler registered (nothing can wake a thread)"
            : irq == WII_IRQ_DSP_AI ? "idle: AI DMA started but no AI interrupt handler registered"
            : "idle: an interrupt was raised by a hook but the guest registered no handler for it");
        __builtin_trap();
    }
    if (fire) {
        if (wait && g_gx_open) {                        /* nothing due: the GX thread's end, or what is due first */
            const uint64_t t0 = wii_irq_now_ns();
            if (nsmbw_idle_hook) nsmbw_idle_hook(1);
            const int done = nsmbw_gx_done_hook(wii_irq_turbo ? UINT64_MAX : wait);
            if (nsmbw_idle_hook) nsmbw_idle_hook(0);
            if (done) return;                           /* raised at the next look, before anything else */
            if (irq == WII_IRQ_PI_VI) return;           /* held back (wii_irq.h) */
            const uint64_t t = wii_irq_now_ns() - t0;
            wait = t < wait ? wait - t : 0;
        }
        if (wait && wii_dvdthread_open()) {             /* nothing due: a read that finishes meanwhile comes first */
            const uint64_t t0 = wii_irq_now_ns();
            wii_prof_enter(WII_PROF_DVD);
            const int ready = wii_dvdthread_wait(wii_irq_turbo ? UINT64_MAX : wait);
            wii_prof_leave();
            const uint64_t t = wii_irq_now_ns() - t0;
            if (!wii_irq_turbo) wii_irq_slept_ns += t;
            if (ready && dvd_deliver(ctx, base)) return;
            wait = t < wait ? wait - t : 0;
        }
        if (wait) {
            wii_prof_enter(WII_PROF_IDLE); if (nsmbw_idle_hook) nsmbw_idle_hook(1);
            wii_irq_sleep_ns(wait);
            if (nsmbw_idle_hook) nsmbw_idle_hook(0);
            wii_prof_leave();
        }
        wii_pacer_fire(fire, wii_irq_now_ns());
    }
    if (irq == WII_IRQ_DSP_AI) {                        /* the DSP finished the last frame: resume callback first */
        wii_prof_enter(WII_PROF_AX);
        const int ax = wii_axthread_wait();             /* its results are read from here on */
        wii_prof_leave();
        if (ax < 0) dsp_fatal(wii_axthread_error());
        if (const uint32_t task = wii_dsp_take_resume())
            if (const uint32_t res = wii_load_u32(task + WII_DSP_TASK_RES_CB)) {
                wii_prof_enter(WII_PROF_DSP_CB); deliver_call(ctx, base, res, task); wii_prof_leave();
            }
    }
    wii_prof_enter(irq == WII_IRQ_PI_VI ? WII_PROF_IRQ_VI : irq == WII_IRQ_DSP_AI ? WII_PROF_IRQ_AI : WII_PROF_IRQ_OTHER);
    deliver_interrupt(ctx, base, irq, handler);
    wii_prof_leave();
}

/* __VIRetraceHandler(interrupt, context), registered in slot 24 by VIInit. Identified: reads VI DI0-DI3
 * (0xCC002030..3C) and clears the bit-15 ones; for DI0/DI1: retraceCount (r13-19988)++, pre-retrace callback
 * (r13-20032)(count), flush of VI shadow registers to hardware, post-retrace callback (r13-20036)(count),
 * OSWakeupThread(&retraceQueue at r13-20024). HLE keeps the counter, both callbacks and the wakeup in that
 * order. NOT done: VI register flush (display config, next framebuffer: the GX/display layer will take it from
 * VISetNextFrameBuffer instead), position callback (DI2/DI3), the OSSetCurrentContext dance around callbacks,
 * STM VI-dimming ioctl (sub_801B6A40). */
uint32_t nsmbw_log_calls_at;                            /* launcher --log-calls-at RETRACE N */
void (*nsmbw_retrace_hook)(uint32_t count);             /* launcher: --stop-at-retrace, 3DS timeout/heartbeat/buttons */
unsigned long long nsmbw_log_calls_n;
WII_HOOK(801BBBD0, "__VIRetraceHandler", 0x80C, 0x5C048C10u, "HLE: retraceCount++, pre/post callbacks, wake retrace queue")
{
    wii_gxfifo_end_frame();                             /* hand this frame's GX stream + display lists to the consumer */
    const uint32_t sda = ctx.r13.u32;
    const uint32_t count = wii_load_u32(sda - 19988) + 1;
    wii_store_u32(sda - 19988, count);
    if (count == nsmbw_log_calls_at && nsmbw_log_calls_at) {    /* launcher --log-calls-at R N */
        std::printf("       call log: retrace %u, next %llu guest calls\n", count, nsmbw_log_calls_n);
        wii_trace_log_calls = nsmbw_log_calls_n;
    }
    if (wii_input_script_count() || wii_input_live_active()) {   /* 3DS buttons, else launcher --press (by retrace) */
        static uint32_t last;
        static bool said_live;
        int live = 0;
        const uint32_t b = wii_input_buttons(count, &live);
        if (live && !said_live) { said_live = true; std::printf("       input: live buttons from retrace %u on, script off\n", count); }
        if (b != last) {
            std::printf("       input: retrace %u buttons 0x%04X%s\n", count, b & 0xFFFFu, b & WII_INPUT_SHAKE ? " + shake" : "");
            if (b & ~last & WII_INPUT_SHAKE) wii_wpad_shake(0);
            WiiRemoteInput in;
            wii_wpad_get_input(0, &in);
            in.buttons = b & WPAD_CORE_BUTTON_MASK;
            wii_wpad_set_input(0, &in);
            last = b;
        }
        static float tilt;                              /* platforms that tip with the remote (1-2): pad_tilt.h */
        const float t = wii_input_tilt(b);
        if (t != tilt) wii_wpad_tilt(0, tilt = t);
    }
    if (nsmbw_retrace_hook) nsmbw_retrace_hook(count);   /* may not return (launcher stop) */
    if (const uint32_t pre = wii_load_u32(sda - 20032)) { ctx.r3.u64 = count; call_guest(ctx, base, pre); }
    if (const uint32_t post = wii_load_u32(sda - 20036)) { ctx.r3.u64 = count; call_guest(ctx, base, post); }
    ctx.r3.u64 = sda - 20024;
    call_guest(ctx, base, 0x801B5D80u);                 /* OSWakeupThread(&retraceQueue) */
}

/* ---- GX draw done --------------------------------------------------------------------------------
 * GXDrawDone: writes BP 0x45000002 ("draw done") to the WG pipe, flushes, clears the byte r13-19872 and
 * sleeps on the queue r13-19880 until it is set. Only function in the DOL that sends that command (name from
 * the RVL SDK; callers include the EGG display code sub_802BB660). The byte is set by the PE finish handler
 * (sub_801C5200, interrupt 19: acks PE, flag = 1, draw-done callback r13-19868, OSWakeupThread).
 * HLE: nothing replaces the GPU, so the stream counts as consumed the moment it is sent: raise interrupt 19,
 * then run the ORIGINAL GXDrawDone. The idle loop delivers it to the game's own handler once the caller
 * sleeps. Raised before the original clears the flag, which is safe: delivery is only possible after.
 * GX thread mode (wii_gxthread.h, launcher): first wait until the GX thread has processed every byte the game
 * sent before this call - the point where the real CPU waits for the real GPU (the game changes the data GX read
 * only after it, measured with --gx-hazard).
 * nsmbw_gx_send_hook sends everything and returns 1 if it is all processed (or waited for that); 0: the caller sleeps in
 * the idle loop as on the console, which delivers the sound interrupts and finished disc reads due meanwhile (not the
 * retrace: wii_irq_vi_hold) and raises PE finish when nsmbw_gx_done_hook says so. */
extern "C" PPC_FUNC(__imp__sub_801C4EA0);     /* the recompiled original */
WII_HOOK(801C4EA0, "GXDrawDone", 0xCC, 0xCFBFB66Eu, "original, with the PE finish interrupt raised for the idle loop")
{
    if (nsmbw_gx_send_hook && !nsmbw_gx_send_hook()) g_gx_open = true;
    else wii_irq_raise(WII_IRQ_PI_PE_FINISH);
    wii_call_guest(__imp__sub_801C4EA0, ctx, base);
}
WII_VERIFY(801C5200, "GXFinishInterruptHandler", 0x80, 0xE790036Du, "run by the idle loop after GXDrawDone");

/* ---- Wii Remote: WPAD/KPAD API HLE (see wii_wpad.h) ---------------------------------------------
 * The Bluetooth stack never runs. Call chain that reached it: EGG controller manager ctor (sub_802BD4A0)
 * -> KPADInitEx -> WPADInit -> WUDInit (sub_801F3190) -> ... -> IOS_Open("/dev/usb/oh1/57e/305").
 * Identification (no symbols, all from the game's code):
 *  - KPAD work area 0x803A1AC8, 4 x 1400 bytes; KPADReadEx copies 22 x 8 = 0xB0 bytes per KPADStatus.
 *  - WPAD per-channel structs are reached through the pointer table 0x8039E330 [chan]; offsets used below
 *    (+2208/+2212/+2216 callbacks, +2236 status, +2241 device type) identify each setter/getter.
 * Game-called WPAD functions that only touch WPAD/WUD globals or SC are left recompiled: WPADEnableMotor
 * 801E15B0, WPADIsMotorEnabled 801E15F0, WPADSaveConfig 801E1820, WPADGet/SetSpeakerVolume 801E3420/3460,
 * 801E0F00 / 801E5450 (byte/word flag setters), the WUD forwarders 801DFAC0..801DFB20 (WUD state is never
 * "setup", so the sync functions do nothing; 801F8EC0 returns the BT work-memory size 0x14A78).
 * Everything else the game calls directly in WPAD is hooked below; unmodelled ones stop the run (exit 12). */
#include "wii_wpad.h"

static void run_calls(PPCContext& __restrict ctx, uint8_t* base, const WiiWpadCall* c, int n)
{
    for (int i = 0; i < n; i++) { ctx.r3.u64 = c[i].r3; ctx.r4.s64 = (int32_t)c[i].r4; call_guest(ctx, base, c[i].fn); }
}

/* KPADInitEx(KPADUnifiedWpadStatus* bufs, u32 len). Identified: only caller is the EGG controller manager
 * ctor (r3 = this+32, r4 = 64); `if (!flag r13-19332) { WPADInit(); memset(0x803A1AC8, 0, 5600); ...per
 * channel: WPADSetConnectCallback(ch, 0x801EDF40), WPADSetExtensionCallback(ch, 0x801EE230), defaults }`.
 * HLE: clear the work area, set the flag. The ring buffer is not used: KPADReadEx is replaced too. */
WII_HOOK(801EDAF0, "KPADInitEx", 0x444, 0x07B08F43u, "HLE: no Bluetooth; virtual remotes (wii_wpad.c)")
{
    (void)base;
    wii_kpad_init(ctx.r13.u32 - 19332);
}

/* Shared body of KPADRead (801ED3A0: r6 = 0, r7 = 0) and KPADReadEx (801ED3B0: r7 = 1):
 * (chan, KPADStatus* buf, u32 len, s32* err, isEx) -> sample count. Identified from its error codes
 * (-5 not initialised, -3 WPADGetStatus() != 3, -4 re-entered, -2 WPADProbe == -1) and the 0xB0-byte copy.
 * HLE: reports a pending connect/disconnect first (KPAD's connect callback 801EDF40 calls the game's
 * callback at work+1360 with (chan, reason)), then one sample of the virtual remote. */
WII_HOOK(801ED3C0, "KPADReadEx", 0x72C, 0x18C7C97Du, "HLE: one KPADStatus from the virtual remote")
{
    const uint32_t chan = ctx.r3.u32, buf = ctx.r4.u32, len = ctx.r5.u32, errp = ctx.r6.u32;
    const int is_ex = ctx.r7.u32 != 0;
    WiiWpadCall calls[2];
    run_calls(ctx, base, calls, wii_wpad_poll_connect(chan, calls));
    int32_t err;
    const int32_t n = wii_kpad_read(chan, buf, len, is_ex, &err);
    if (errp) wii_store_u32(errp, (uint32_t)err);
    ctx.r3.s64 = n;
}

/* WPADGetStatus: `b WUDGetStatus` (801F3530). KPADReadEx compares it with 3. */
WII_HOOK(801DFB30, "WPADGetStatus", 0x4, 0x87874838u, "HLE: 3 (setup) once KPADInitEx ran")
{
    (void)base;
    ctx.r3.s64 = wii_wpad_get_status();
}

/* WPADProbe(chan, u32* type): *type = wpd->devType (+2241) if type; returns wpd->status (+2236),
 * -1 if devType == 253, -2 while +2268 == 0. Also called by KPADReadEx and the game. */
WII_HOOK(801E0F40, "WPADProbe", 0x8C, 0x81C99654u, "HLE: virtual remote connection state")
{
    (void)base;
    ctx.r3.s64 = wii_wpad_probe(ctx.r3.u32, ctx.r4.u32);
}

/* Callback setters: old = wpd->cb; wpd->cb = r4; return old, under interrupts off. KPADInitEx passes its
 * connect handler 801EDF40 to the +2212 one and its extension handler 801EE230 to the +2216 one, which names
 * them; the +2208 slot is set only by game code (0x80172EA0...) and is not named. Stored only; connect
 * callbacks are fired from KPADReadEx (approximation: on hardware they come from the BT thread). */
WII_HOOK(801E1060, "WPADSetConnectCallback", 0x88, 0xC7185C8Eu, "HLE: stored, fired on connection change")
{
    (void)base;
    ctx.r3.u64 = wii_wpad_set_callback(WII_WPAD_CB_CONNECT, ctx.r3.u32, ctx.r4.u32);
}
WII_HOOK(801E0FD0, "WPADSetExtensionCallback", 0x88, 0x514B82A6u, "HLE: stored, never fired (no extensions)")
{
    (void)base;
    ctx.r3.u64 = wii_wpad_set_callback(WII_WPAD_CB_EXTENSION, ctx.r3.u32, ctx.r4.u32);
}
WII_HOOK(801E10F0, "WPADSet?Callback(+2208)", 0x5C, 0x4BB0168Eu, "HLE: stored, never fired (unknown event)")
{
    (void)base;
    ctx.r3.u64 = wii_wpad_set_callback(WII_WPAD_CB_SLOT2208, ctx.r3.u32, ctx.r4.u32);
}

/* WPADControlMotor(chan, cmd): returns if no remote; if the global motor-enable flag (r13-19400, set by
 * WPADEnableMotor 801E15B0) allows it, wpd+2260 = (cmd != 0), wpd+2256 = 1 (send). HLE: state recorded only;
 * the 3DS has no rumble. Not checked: whether the global enable flag matters to the game. */
WII_HOOK(801E14E0, "WPADControlMotor", 0xCC, 0xB7CDD266u, "HLE: recorded, no rumble")
{
    (void)base;
    wii_wpad_control_motor(ctx.r3.u32, ctx.r4.u32);
}

/* Not modelled yet: stop the run when the game reaches them (they read the per-channel WPAD struct). */
static void wpad_todo(const char* what)
{
    if (wii_wpad_fatal_hook) wii_wpad_fatal_hook(what);
    __builtin_trap();
}
#define WPAD_TODO(ADDR, NAME, SIZE, FNV, WHY) \
    WII_HOOK(ADDR, NAME, SIZE, FNV, "stops the run: " WHY) { (void)ctx; (void)base; wpad_todo(NAME ": not implemented (" WHY ")"); }

/* Speaker: WPADSendStreamData sends output report 0x18 (speaker data, `li r3,24`); WPADCanSendStreamData
 * calls the same busy check 801E34B0 and returns a bool; WPADControlSpeaker(chan, cmd, cb) is the big state
 * machine around wpd+2108, which 801E1DD0 returns. Callers: nw4r RemoteSpeaker (0x80270410) and 0x8017xxxx. */
WPAD_TODO(801E1E20, "WPADControlSpeaker", 0x15FC, 0x44E04CF4u, "remote speaker")
WPAD_TODO(801E35F0, "WPADCanSendStreamData", 0x84, 0xA4FDA095u, "remote speaker")
WPAD_TODO(801E3680, "WPADSendStreamData", 0x210, 0x5F5B193Au, "remote speaker")
WPAD_TODO(801E1DD0, "WPAD speaker state getter (+2108)", 0x44, 0x0706D904u, "remote speaker")
/* WPADGetInfoAsync(chan, WPADInfo* info, cb). Identified from the body: status (+2236) == -1 -> -1; +2268 == 0
 * or busy (+2444) -> -2; else busy = 1, +2440 = cb, and a 48-byte command {0x15 (output report "status
 * request"), ..., +40 info, +44 completion 801E1260} is queued; on an error cb(chan, err) runs at once. The
 * status-report parser 801E6D10 fills the channel's 24-byte block at +2104 and copies it to the pending buffer
 * (+2128); 801E1260 then calls cb and clears busy. Callers: the game's 8016F5D0 (buffer 0x80377D68 +
 * chan*24, cb 8016F590, which copies the info on 0 and clears its copy on -1; the game reads back only the
 * battery byte +20, getter 8016F460) and 80173920 (not reached yet; cb 801739B0 sets a ready flag on 0).
 * HLE: no report round trip; info filled from the virtual remote and cb(chan, result) run BEFORE returning
 * (APPROXIMATION, like the IOS hooks). Busy (-2) never happens. Success code 0 passed to cb is from the game's
 * callback (it tests r4 == 0), not traced through the BT receive path. */
WII_HOOK(801E12C0, "WPADGetInfoAsync", 0x220, 0x8974D78Du, "HLE: info of the virtual remote, callback at once")
{
    const uint32_t chan = ctx.r3.u32, info = ctx.r4.u32, cb = ctx.r5.u32;
    const int32_t res = wii_wpad_get_info(chan, info);
    if (cb) { WiiWpadCall c = { cb, chan, (uint32_t)res }; run_calls(ctx, base, &c, 1); }
    ctx.r3.s64 = res;
}
/* If no remote is busy, calls WUD (801F62D0) and queues a request with 801E1630: probably WPADDisconnect. */
WPAD_TODO(801E0E40, "WPADDisconnect?", 0xC0, 0x896ED92Fu, "would reach the BT stack")
/* Returns wpd+2435 (byte). Unidentified getter, called from 0x80173620. */
WPAD_TODO(801DFB40, "WPAD byte getter (+2435)", 0x44, 0xE054F29Fu, "unidentified")
/* 801DFBD0(enable), called by the game (sub_800DC480), stays recompiled: `if (WUDGetStatus() == 3 && 801F51A0()
 * == 0) { 801F3C50(0, enable); return 1; } return 0;`. WUDGetStatus (801F3530) reads a byte that only the WUD
 * state machine writes, and WUDInit is reachable only through KPADInitEx (replaced), so it returns 0 here.
 * The BT-touching callee stops the run in case that is ever wrong. */
WPAD_TODO(801F3C50, "WUD control (801F3C50)", 0x58, 0xB54A7356u, "would reach the BT stack")
