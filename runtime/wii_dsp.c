/* wii_dsp.c - see wii_dsp.h */
#include "wii_dsp.h"
#include "wii_mem.h"

static uint32_t task_booted, resume_due, first_word, list_addr, list_size;
static uint64_t frames;

void wii_dsp_reset(void) { task_booted = resume_due = first_word = list_addr = list_size = 0; frames = 0; }

uint32_t wii_dsp_boot_task(uint32_t task)
{
    task_booted = task;
    wii_store_u32(task + WII_DSP_TASK_STATE, WII_DSP_STATE_RUN);
    return wii_load_u32(task + WII_DSP_TASK_INIT_CB);
}

int wii_dsp_mail(uint32_t mail)
{
    if (!first_word) {
        if ((mail >> 16) != (WII_AX_MAIL_CMDLIST >> 16) || !(mail & 0xFFFFu) || !task_booted) return -1;
        first_word = mail;
        return 0;
    }
    const uint32_t size = first_word & 0xFFFFu;
    first_word = 0;
    if (!wii_translate(mail, size)) return -1;               /* list must be in guest RAM */
    list_addr = mail;
    list_size = size;
    frames++;
    resume_due = task_booted;
    return 1;
}

uint32_t wii_dsp_cmdlist_addr(void) { return list_addr; }
uint32_t wii_dsp_cmdlist_size(void) { return list_size; }
uint64_t wii_dsp_frames(void) { return frames; }

int wii_dsp_assert_task(uint32_t task)
{
    if (!task || task != task_booted) return -1;
    resume_due = task;
    return 0;
}

uint32_t wii_dsp_take_resume(void)
{
    const uint32_t t = resume_due;
    resume_due = 0;
    return t;
}
