#include "wii_os_dump.h"
#include "wii_mem.h"

/* OSThread (RVL SDK), offsets confirmed in OSResumeThread sub_801B5B00 (lhz 712 state, lwz 716 suspend,
 * lwz 720 priority, lwz 736 link) and SelectThread sub_801B4EA0 (lwz 732 queue). The OSContext is at 0:
 * gpr[i] @4*i, lr @0x84, srr0 @0x198. */
enum { T_STATE = 0x2C8, T_SUSPEND = 0x2CC, T_PRIO = 0x2D0, T_QUEUE = 0x2DC, T_ACTIVE_NEXT = 0x2FC, T_MAX = 64 };
enum { LM_ACTIVE_HEAD = 0x800000DC, LM_CURRENT = 0x800000E4 };

static const char* label(const char* (*name)(uint32_t), uint32_t a)
{
    const char* s = name ? name(a) : 0;
    return s ? s : "?";
}

static int ram(uint32_t a, uint32_t n) { return a && wii_translate(a, n) != 0; }

void wii_os_dump_threads(FILE* out, const char* (*name)(uint32_t))
{
    uint32_t t = wii_load_u32(LM_ACTIVE_HEAD), cur = wii_load_u32(LM_CURRENT);
    int n = 0;
    fprintf(out, "guest OS threads (active queue at 0x%08X, current 0x%08X):\n", LM_ACTIVE_HEAD, cur);
    while (ram(t, 0x318) && n++ < T_MAX) {
        const uint16_t st = wii_load_u16(t + T_STATE);
        const char* sn = st == 1 ? "ready" : st == 2 ? "running" : st == 4 ? "waiting" : st == 8 ? "moribund" : "?";
        uint32_t sp = wii_load_u32(t + 4), i;
        fprintf(out, "  thread 0x%08X%s state %u (%s) suspend %d prio %d queue 0x%08X  saved pc %s lr %s\n",
                t, t == cur ? " [current]" : "", st, sn, (int32_t)wii_load_u32(t + T_SUSPEND), (int32_t)wii_load_u32(t + T_PRIO),
                wii_load_u32(t + T_QUEUE), label(name, wii_load_u32(t + 0x198)), label(name, wii_load_u32(t + 0x84)));
        fprintf(out, "      stack:");
        for (i = 0; i < 10 && ram(sp, 8); i++) {   /* back chain: [sp] = caller frame, [frame+4] = saved LR */
            const uint32_t up = wii_load_u32(sp);
            if (!ram(up, 8) || up <= sp) break;
            fprintf(out, " %s", label(name, wii_load_u32(up + 4)));
            sp = up;
        }
        fprintf(out, "\n");
        t = wii_load_u32(t + T_ACTIVE_NEXT);
    }
    if (n == 0) fprintf(out, "  (none)\n");
    /* __OSInterruptHandlers: 32 entries at 0x80003040, cleared by __OSInterruptInit (sub_801B11E0). */
    fprintf(out, "guest interrupt handlers (0x80003040):");
    for (n = 0; n < 32; n++) {
        const uint32_t h = wii_load_u32(0x80003040u + 4u * (uint32_t)n);
        if (h) fprintf(out, " [%d] %s", n, label(name, h));
    }
    fprintf(out, "\n");
}
