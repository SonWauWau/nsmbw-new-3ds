/* snd_ndsp.c - see snd_ndsp.h */
#include "snd_ndsp.h"
#include "wii_audio.h"
#include "wii_ax.h"
#include <stdio.h>
#include <string.h>

enum { BUFS = 4, LEN = 384 };           /* 4 x 12 ms behind the ring */
Result snd_result = -1;
volatile u32 snd_blocks;
u32 snd_emu_info[4];
static ndspWaveBuf g_wb[BUFS];
static s16* g_mem;
static volatile int g_on;
static u8 g_stub[0x400];                /* emulator only: never run, see snd_ndsp.h */

int snd_emulator(void)
{
    /* type 0x20000 = emulator information (Citra, Azahar); 0x10000 = Luma3DS information (real console only) */
    s64 v = 0, luma = 0;
    const Result e = svcGetSystemInfo(&v, 0x20000, 0), l = svcGetSystemInfo(&luma, 0x10000, 0);
    snd_emu_info[0] = e; snd_emu_info[1] = (u32)v; snd_emu_info[2] = l; snd_emu_info[3] = (u32)luma;
    return R_SUCCEEDED(e) && v != 0 && !(R_SUCCEEDED(l) && luma != 0);
}

/* every DSP frame (4.9 ms), on libctru's ndsp thread: refill what has been played */
static void refill(void* arg)
{
    (void)arg;
    if (!g_on) return;
    for (int i = 0; i < BUFS; i++) {
        ndspWaveBuf* w = &g_wb[i];
        if (w->status != NDSP_WBUF_FREE && w->status != NDSP_WBUF_DONE) continue;
        wii_audio_pull(w->data_pcm16, LEN);
        DSP_FlushDataCache(w->data_pcm16, LEN * 4);
        ndspChnWaveBufAdd(0, w);
        snd_blocks++;
    }
}

int snd_start(void)
{
    FILE* f = fopen("sdmc:/3ds/dspfirm.cdc", "rb");
    if (f) fclose(f);
    else {
        if (!snd_emulator()) return SND_NO_FIRM;
        memcpy(g_stub + 0x100, "DSP1", 4);
        ndspUseComponent(g_stub, sizeof g_stub, 0xFF, 0xFF);
    }
    snd_result = ndspInit();
    if (R_FAILED(snd_result)) return SND_FAILED;
    g_mem = linearAlloc(BUFS * LEN * 4);
    if (!g_mem) { ndspExit(); return SND_FAILED; }
    memset(g_mem, 0, BUFS * LEN * 4);
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnReset(0);
    ndspChnSetInterp(0, NDSP_INTERP_POLYPHASE);
    ndspChnSetRate(0, WII_AX_RATE);
    ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
    float mix[12] = { 1.0f, 1.0f };
    ndspChnSetMix(0, mix);
    memset(g_wb, 0, sizeof g_wb);
    for (int i = 0; i < BUFS; i++) { g_wb[i].data_pcm16 = g_mem + 2 * LEN * i; g_wb[i].nsamples = LEN; g_wb[i].status = NDSP_WBUF_FREE; }
    g_on = 1;
    ndspSetCallback(refill, NULL);
    return SND_OK;
}

int snd_on(void) { return g_on; }
void snd_stop(void)
{
    if (!g_on) return;
    g_on = 0;
    ndspSetCallback(NULL, NULL);
    ndspChnWaveBufClear(0);
    svcSleepThread(20 * 1000 * 1000);
    ndspExit();
}
