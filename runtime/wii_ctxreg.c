/* wii_ctxreg.c - the way from the runtime into the recompiled code when ctx lives in a register (wii_ctxreg.h, WII_CTX_REG) */
#include "wii_ctxreg.h"
#ifdef WII_CTX_REG
#ifdef __arm__
__asm__(".section .text.wii_guest_enter,\"ax\",%progbits\n\t.arm\n\t.align 2\n\t.global wii_guest_enter\n\t.type wii_guest_enter, %function\n"
        "wii_guest_enter:\n\tpush {r9, lr}\n\tmov r9, r1\n\tblx r0\n\tpop {r9, pc}\n\t.size wii_guest_enter, .-wii_guest_enter\n\t.text\n");
#else
__asm__(".text\n\t.globl wii_guest_enter\n\t.type wii_guest_enter, @function\n"
        "wii_guest_enter:\n\tpushq %r15\n\tmovq %rsi, %r15\n\tcall *%rdi\n\tpopq %r15\n\tret\n\t.size wii_guest_enter, .-wii_guest_enter\n");
#endif
#endif
typedef int wii_ctxreg_not_empty;
