/* wii_fiber.c - see wii_fiber.h */
#define _DEFAULT_SOURCE   /* MAP_ANONYMOUS, madvise, posix_memalign under -std=c11 */
#include "wii_fiber.h"
#include <stdint.h>
#include <stdlib.h>

#if defined(WII_FIBER_UCONTEXT)
/* ---------------------------------------------------------------- ucontext (Linux host) */
#include "wii_memstat.h"
#include <sys/mman.h>
#include <ucontext.h>

struct WiiFiber {
    ucontext_t uc;
    void (*entry)(void*);
    void* arg;
    void* stack;
    size_t size;
};
static WiiFiber g_self;
static WiiFiber* g_start;   /* makecontext passes only ints: the fiber being started */

static void trampoline(void)
{
    WiiFiber* f = g_start;
    g_start = NULL;
    f->entry(f->arg);
    abort();                /* entry must not return */
}

WiiFiber* wii_fiber_self(void) { return &g_self; }
const char* wii_fiber_backend(void) { return "ucontext"; }

static __attribute__((noinline)) void init_uc(WiiFiber* f)   /* own frame: no locals live across getcontext */
{
    getcontext(&f->uc);
    f->uc.uc_stack.ss_sp = f->stack;
    f->uc.uc_stack.ss_size = f->size;
    f->uc.uc_link = NULL;
    makecontext(&f->uc, trampoline, 0);
}

WiiFiber* wii_fiber_create(void (*entry)(void*), void* arg, size_t stack_bytes)
{
    WiiFiber* f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->stack = mmap(NULL, stack_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (f->stack == MAP_FAILED) { free(f); return NULL; }
    madvise(f->stack, stack_bytes, MADV_NOHUGEPAGE);   /* page-exact wii_fiber_stack_depth */
    f->size = stack_bytes;
    f->entry = entry;
    f->arg = arg;
    init_uc(f);
    return f;
}

void wii_fiber_switch(WiiFiber* from, WiiFiber* to)
{
    g_start = to;           /* read by trampoline when `to` runs for the first time; ignored otherwise */
    swapcontext(&from->uc, &to->uc);
}

size_t wii_fiber_stack_depth(const WiiFiber* f)
{
    return f->stack ? wii_memstat_stack_depth(f->stack, f->size) : 0;
}

#elif defined(WII_FIBER_ASM)
/* ---------------------------------------------------------------- one host thread, own switch */
#define PAINT 0xA5C3E10Fu
struct WiiFiber {
    void* sp;               /* while suspended: its registers are on its own stack from here up */
    void (*entry)(void*);
    void* arg;
    uintptr_t lo, hi;       /* painted stack [lo, hi) */
};
static WiiFiber g_self;

void wii_fiber_swap(void** save_sp, void* load_sp);
void wii_fiber_boot(void);
#if defined(__arm__)
/* 26 words: FPSCR, d8-d15, r4-r11, return address; a multiple of 8, so the stack stays aligned */
#define FRAME_WORDS 26
__asm__(".text\n.arm\n.align 2\n"
        ".global wii_fiber_swap\n.type wii_fiber_swap, %function\n"
        "wii_fiber_swap:\n"
        "  push {r4-r11, lr}\n  vpush {d8-d15}\n  vmrs r2, fpscr\n  push {r2}\n"
        "  str sp, [r0]\n  mov sp, r1\n"
        "  pop {r2}\n  vmsr fpscr, r2\n  vpop {d8-d15}\n  pop {r4-r11, pc}\n"
        ".size wii_fiber_swap, .-wii_fiber_swap\n"
        ".global wii_fiber_boot\n.type wii_fiber_boot, %function\n"
        "wii_fiber_boot:\n  mov r0, r4\n  bl wii_fiber_begin\n"
        ".size wii_fiber_boot, .-wii_fiber_boot\n");
static void first_frame(uint32_t* f, WiiFiber* me)
{
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));     /* the creator's rounding / flush mode */
    f[0] = fpscr; f[17] = (uint32_t)me; f[25] = (uint32_t)wii_fiber_boot;
}
#elif defined(__x86_64__)
/* 8 quads: MXCSR + x87 control word, r15 r14 r13 r12 rbx rbp, return address */
#define FRAME_WORDS 16
__asm__(".text\n.global wii_fiber_swap\n.type wii_fiber_swap, @function\n"
        "wii_fiber_swap:\n"
        "  push %rbp\n  push %rbx\n  push %r12\n  push %r13\n  push %r14\n  push %r15\n"
        "  sub $8, %rsp\n  stmxcsr (%rsp)\n  fnstcw 4(%rsp)\n"
        "  mov %rsp, (%rdi)\n  mov %rsi, %rsp\n"
        "  ldmxcsr (%rsp)\n  fldcw 4(%rsp)\n  add $8, %rsp\n"
        "  pop %r15\n  pop %r14\n  pop %r13\n  pop %r12\n  pop %rbx\n  pop %rbp\n  ret\n"
        ".size wii_fiber_swap, .-wii_fiber_swap\n"
        ".global wii_fiber_boot\n.type wii_fiber_boot, @function\n"
        "wii_fiber_boot:\n  mov %r12, %rdi\n  call wii_fiber_begin\n"
        ".size wii_fiber_boot, .-wii_fiber_boot\n");
static void first_frame(uint32_t* w, WiiFiber* me)
{
    uint64_t* f = (uint64_t*)w;
    __asm__ volatile("stmxcsr (%0)\n fnstcw 4(%0)" : : "r"(w) : "memory");
    f[4] = (uint64_t)me; f[7] = (uint64_t)wii_fiber_boot;
}
#else
#  error "WII_FIBER_ASM: ARM or x86-64 only"
#endif

__attribute__((used)) void wii_fiber_begin(WiiFiber* f)
{
    f->entry(f->arg);
    abort();                /* entry must not return */
}

WiiFiber* wii_fiber_self(void) { return &g_self; }
const char* wii_fiber_backend(void) { return "own switch"; }

WiiFiber* wii_fiber_create(void (*entry)(void*), void* arg, size_t stack_bytes)
{
    WiiFiber* f = calloc(1, sizeof *f);
    uint32_t* stack = stack_bytes >= 4096 ? malloc(stack_bytes) : NULL;
    if (!f || !stack) { free(f); free(stack); return NULL; }
    const uintptr_t top = ((uintptr_t)stack + stack_bytes) & ~(uintptr_t)15;
    uint32_t* const frame = (uint32_t*)top - FRAME_WORDS;
    f->entry = entry;
    f->arg = arg;
    f->lo = ((uintptr_t)stack + 3) & ~(uintptr_t)3;
    f->hi = top;
    for (uint32_t* p = (uint32_t*)f->lo; p < frame; p++) *p = PAINT;
    for (unsigned i = 0; i < FRAME_WORDS; i++) frame[i] = 0;
    first_frame(frame, f);
    f->sp = frame;
    return f;
}

void wii_fiber_switch(WiiFiber* from, WiiFiber* to) { wii_fiber_swap(&from->sp, to->sp); }

size_t wii_fiber_stack_depth(const WiiFiber* f)
{
    if (!f->lo) return 0;
    const uint32_t* p = (const uint32_t*)f->lo;
    while (p < (const uint32_t*)f->hi && *p == PAINT) p++;
    return f->hi - (uintptr_t)p;
}

#elif defined(WII_FIBER_THREADS)
/* ---------------------------------------------------------------- threads + semaphores */
#  if defined(__3DS__)
#    include <3ds.h>
typedef LightSemaphore wsem;
static void sem_setup(wsem* s) { LightSemaphore_Init(s, 0, 1); }
static void sem_wait1(wsem* s) { LightSemaphore_Acquire(s, 1); }
static void sem_post1(wsem* s) { LightSemaphore_Release(s, 1); }
#  else
#    include <pthread.h>
#    include <semaphore.h>
typedef sem_t wsem;
static void sem_setup(wsem* s) { sem_init(s, 0, 0); }
static void sem_wait1(wsem* s) { while (sem_wait(s) != 0) {} }
static void sem_post1(wsem* s) { sem_post(s); }
#  endif

#define PAINT 0xA5C3E10Fu

struct WiiFiber {
    wsem run;               /* released by whoever switches to this fiber */
    wsem ready;             /* creation handshake: stack painted */
    void (*entry)(void*);
    void* arg;
    size_t size;
    uintptr_t base;         /* lowest stack byte if known (host), else 0 */
    uintptr_t top, lo, hi;  /* stack top seen at thread start, painted [lo, hi) */
};
static WiiFiber g_self;
static int g_self_init;

WiiFiber* wii_fiber_self(void)
{
    if (!g_self_init) { sem_setup(&g_self.run); g_self_init = 1; }
    return &g_self;
}
const char* wii_fiber_backend(void) { return "threads"; }

static __attribute__((noinline)) void paint(WiiFiber* f)
{
    volatile unsigned char here = 0;
    uintptr_t top = (uintptr_t)&here, lo = top - f->size + 4096, hi = top - 512;
    if (f->base && lo < f->base + 256) lo = f->base + 256;
    lo = (lo + 3) & ~(uintptr_t)3;
    hi &= ~(uintptr_t)3;
    f->top = top; f->lo = lo; f->hi = hi;
    for (volatile uint32_t* p = (volatile uint32_t*)lo; p < (volatile uint32_t*)hi; p++) *p = PAINT;
}

static void start(WiiFiber* f)
{
    paint(f);
    sem_post1(&f->ready);
    sem_wait1(&f->run);     /* first switch to this fiber */
    f->entry(f->arg);
    abort();                /* entry must not return */
}

#  if defined(__3DS__)
static void thread_main(void* p) { start((WiiFiber*)p); }
#  else
static void* thread_main(void* p) { start((WiiFiber*)p); return NULL; }
#  endif

WiiFiber* wii_fiber_create(void (*entry)(void*), void* arg, size_t stack_bytes)
{
    wii_fiber_self();
    WiiFiber* f = calloc(1, sizeof *f);
    if (!f) return NULL;
    sem_setup(&f->run);
    sem_setup(&f->ready);
    f->entry = entry;
    f->arg = arg;
    f->size = stack_bytes;
#  if defined(__3DS__)
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    if (!threadCreate(thread_main, f, stack_bytes, prio, -2, true)) { free(f); return NULL; }
#  else
    void* stack = NULL;
    pthread_attr_t at;
    pthread_t t;
    if (posix_memalign(&stack, 4096, stack_bytes)) { free(f); return NULL; }
    f->base = (uintptr_t)stack;
    pthread_attr_init(&at);
    pthread_attr_setstack(&at, stack, stack_bytes);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&t, &at, thread_main, f);
    pthread_attr_destroy(&at);
    if (rc) { free(stack); free(f); return NULL; }
#  endif
    sem_wait1(&f->ready);
    return f;
}

void wii_fiber_switch(WiiFiber* from, WiiFiber* to)
{
    sem_post1(&to->run);
    sem_wait1(&from->run);
}

size_t wii_fiber_stack_depth(const WiiFiber* f)
{
    if (!f->lo) return 0;
    for (const volatile uint32_t* p = (const volatile uint32_t*)f->lo; p < (const volatile uint32_t*)f->hi; p++)
        if (*p != PAINT) return f->top - (uintptr_t)p;
    return f->top - f->hi;
}
#endif
