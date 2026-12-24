/* test_wii_dsp.c - the booted-task answer (state = RUN, init callback returned, nothing else written) and the
 * AX frame mail exchange of wii_dsp.h. Compared against the protocol read from __AXOutNewFrame only. */
#include "wii_dsp.h"
#include "wii_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ok, bad;
static void check(int c, const char* m) { if (c) ok++; else { bad++; printf("FAIL %s\n", m); } }

int main(void)
{
    static uint8_t m1[WII_MEM1_MAP_SIZE], m2[64], before[0x200];
    const uint32_t task = 0x80100000u;
    wii_mem_init(m1, m2);
    memset(m1 + 0x100000 - 0x100, 0xA5, 0x200);
    wii_store_u32(task + 0x00, 0);              /* DSP_TASK_INIT, as DSPAddTask leaves it */
    wii_store_u32(task + 0x28, 0x801A1C50u);    /* init callback */
    memcpy(before, m1 + 0x100000 - 0x100, sizeof before);

    check(wii_dsp_boot_task(task) == 0x801A1C50u, "returns the init callback at +0x28");
    check(wii_load_u32(task) == 1, "task state = RUN");
    check(m1[0x100000] == 0 && m1[0x100003] == 1, "state stored big-endian");
    before[0x100 + 3] = 1;
    check(memcmp(before, m1 + 0x100000 - 0x100, sizeof before) == 0, "no other byte changed");

    wii_store_u32(task + 0x28, 0);
    check(wii_dsp_boot_task(task) == 0, "no callback -> 0");

    /* AX frames: 0xBABE0080 + list address (what __AXOutNewFrame mails) */
    wii_dsp_reset();
    check(wii_dsp_mail(0xBABE0080u) == -1, "no booted task: mail refused");
    wii_dsp_boot_task(task);
    check(wii_dsp_take_resume() == 0, "nothing due after boot");
    check(wii_dsp_mail(0xBABE0080u) == 0, "first word taken");
    check(wii_dsp_take_resume() == 0, "half a list: nothing due");
    check(wii_dsp_mail(0x8037BEA0u) == 1, "list complete");
    check(wii_dsp_cmdlist_addr() == 0x8037BEA0u && wii_dsp_cmdlist_size() == 0x80 && wii_dsp_frames() == 1, "list recorded");
    check(wii_dsp_take_resume() == task, "resume due for the booted task");
    check(wii_dsp_take_resume() == 0, "resume taken once");
    check(wii_dsp_mail(0xBABE0080u) == 0 && wii_dsp_mail(0x8037BF20u) == 1 && wii_dsp_frames() == 2, "second (double-buffered) list");
    check(wii_dsp_cmdlist_addr() == 0x8037BF20u, "second list address");
    check(wii_dsp_mail(0xBABE0080u) == 0 && wii_dsp_mail(0x8037BEA0u) == 1, "third list");
    check(wii_dsp_take_resume() == task && wii_dsp_take_resume() == 0, "two frames before delivery: one resume");

    /* refusals */
    check(wii_dsp_mail(0xCDD10001u) == -1, "other mail refused");
    check(wii_dsp_mail(0xBABE0000u) == -1, "empty list refused");
    check(wii_dsp_mail(0xBABE0080u) == 0 && wii_dsp_mail(0xCC008000u) == -1, "list outside RAM (MMIO) refused");
    check(wii_dsp_mail(0xBABE0080u) == 0, "protocol restarts after a refused address");
    check(wii_dsp_mail(0x81DFFFC0u) == -1, "list running past MEM1 + module RAM refused");
    check(wii_dsp_frames() == 3 && wii_dsp_take_resume() == 0, "refused mails complete nothing");

    /* DSPAssertTask */
    check(wii_dsp_assert_task(task) == 0 && wii_dsp_take_resume() == task, "assert makes the resume due");
    check(wii_dsp_assert_task(0x80200000u) == -1 && wii_dsp_take_resume() == 0, "unknown task refused");
    check(wii_dsp_assert_task(0) == -1, "null task refused");
    printf("dsp tests: %d passed, %d failed\n", ok, bad);
    return bad ? 1 : 0;
}
