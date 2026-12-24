/*
 * wii_dsp.h - function-level stand-in for the audio DSP. No ucode runs; wii_ax.c does the mixing.
 * Modelled:
 *  - boot: on hardware __DSP_boot_task mails the ucode to the DSP, which later replies "initialised" (mail
 *    0xDCD10000) by interrupt; __DSPHandler then sets the task state to RUN and calls the task's init callback.
 *  - AX frames: __AXOutNewFrame (801A1940) mails 0xBABE0000|size then the command list address
 *    (DSPSendMailToDSP), spinning on DSPCheckMailToDSP after each word. HLE: every mail is taken at once,
 *    the list counts as processed at once, and the task's resume callback is due (the AX ucode yields after
 *    a frame and is resumed; AX's resume callback 801A1C60 then sets "DSP ready" or starts the next frame).
 *    DSPAssertTask (AX asks for the task while a frame is still running) makes it due as well.
 * NOT modelled: the command list itself (no voice advances, no mixing: the AI buffers stay silent),
 * DSP interrupts, any other mail, more than one task.
 */
#ifndef WII_DSP_H
#define WII_DSP_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* DSPTaskInfo fields used here (offsets read from __DSPHandler's code; resume = the store at +44 in
 * __AXOutInitDSP 801A1CE0, between init +40 and done +48). */
#define WII_DSP_TASK_STATE    0x00u
#define WII_DSP_TASK_INIT_CB  0x28u
#define WII_DSP_TASK_RES_CB   0x2Cu
#define WII_DSP_STATE_RUN     1u
#define WII_AX_MAIL_CMDLIST   0xBABE0000u   /* high half; low half = list size in bytes */

void     wii_dsp_reset(void);

/* Marks the task as running, remembers it as the only task and returns its init callback (guest address,
 * 0 = none). The caller must call it with r3 = task. */
uint32_t wii_dsp_boot_task(uint32_t task);

/* DSPSendMailToDSP. Returns 0 = first word taken, 1 = command list complete (resume now due), -1 = mail
 * not modelled (protocol state reset; the caller stops the run). */
int      wii_dsp_mail(uint32_t mail);
uint32_t wii_dsp_cmdlist_addr(void);         /* last complete list */
uint32_t wii_dsp_cmdlist_size(void);
uint64_t wii_dsp_frames(void);               /* complete lists so far */

/* DSPAssertTask: 0 = resume due, -1 = not the booted task. */
int      wii_dsp_assert_task(uint32_t task);
/* The task whose resume callback is due (0 = none), and clears it. The caller runs
 * load(task + WII_DSP_TASK_RES_CB)(task) like __DSPHandler would, before the next AI interrupt. */
uint32_t wii_dsp_take_resume(void);

#ifdef __cplusplus
}
#endif
#endif
