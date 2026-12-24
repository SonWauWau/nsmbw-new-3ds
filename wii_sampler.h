/*
 * wii_sampler.h - which GUEST functions the 3DS spends its time in (2026-12-14).
 *
 * wii_prof (wii_prof.h) splits the time into areas; on the world map 86% is "guest code" and nothing says which.
 * There are no signals on the 3DS and a user thread cannot read another thread's PC, but the recompiled code keeps
 * every PPC register in its PPCContext in memory (nsmbw.toml: no *_as_local), so a thread on ANOTHER core can look:
 *   - which wii_prof area core 0 is in (wii_prof_area_now),
 *   - ctx->lr: the return address of the last guest call = inside the running function once it has called anything,
 *     else inside its caller (leaf functions are charged one level up),
 *   - the guest stack: r1 -> back chain -> saved LR at back chain + 4 (PPC EABI frames), i.e. the guest call stack.
 * wii_sampler_take() does that once (lock-free; the guest thread is never stopped). Per sample: area count; for guest
 * code: "self" += function holding ctx->lr, "site" += the exact LR address, "inclusive" += every distinct function
 * on the walked stack (incl. the self one). The reads race with the guest thread: a sample may be torn or stale,
 * which only adds noise (each read is validated: frames in guest RAM, increasing, code addresses in the table).
 * Off-core: the 3DS launcher (main.c) calls it from a thread on core 1 (APT app time limit), the host from a pthread.
 * Cost on the guest core: none (one volatile pointer store per fiber switch, one byte store per wii_prof area change).
 */
#ifndef WII_SAMPLER_H
#define WII_SAMPLER_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif

/* guest function start addresses, ascending (PPCFuncMapping: stride_words = 2 for {size_t guest; PPCFunc* host}) */
void wii_sampler_init(const size_t* guest_addrs, size_t stride_words, size_t n);
/* byte offsets of lr and r1 inside PPCContext (the C++ side passes offsetof); no samples until set */
void wii_sampler_layout(size_t lr_offset, size_t r1_offset);
/* the PPCContext the running guest fiber uses (wii_threads.cpp sets it at every switch); NULL = no sample */
extern const void* volatile wii_sampler_ctx;
void wii_sampler_take(void);                    /* one sample; any thread */
unsigned long long wii_sampler_samples(void);
/* Prints (prefix before every line): area split, top N self functions, inclusive functions, call sites.
 * window = 1: only the samples since the last window report (and starts a new window); 0: the whole run. */
void wii_sampler_report(FILE* f, const char* prefix, int window, unsigned top);
/* the n hottest self functions of the current window (for a short screen line); returns how many */
unsigned wii_sampler_top_self(uint32_t* addr, double* pct, unsigned n);
uint32_t wii_sampler_func_of(uint32_t code_addr);   /* containing function start, 0 = not guest code */
void wii_sampler_reset(void);

#ifdef __cplusplus
}
#endif
#endif
