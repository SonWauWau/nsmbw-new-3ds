/* test_frame_log.c - frame_log.h against sorting everything. Host: gcc -std=c11 -I 3ds/launcher/source test_frame_log.c */
#include <stdio.h>
#include <stdlib.h>
#include "frame_log.h"
static int cmp(const void* a, const void* b) { const float x = *(const float*)a, y = *(const float*)b; return x < y ? 1 : x > y ? -1 : 0; }
int main(void)
{
    unsigned fails = 0, checks = 0, rs = 1;
    static FrameLog l;
    for (int round = 0; round < 500; round++) {
        float v[700]; unsigned over[4] = {0}; const int n = round % 7 ? 1 + (int)(rs % 600) : 2;
        for (int i = 0; i < n; i++) {
            rs = rs * 1664525u + 1013904223u;
            v[i] = (float)(rs >> 20) / 100.0f + 1;
            const FrameRec r = {.count = (uint32_t)i, .ms = v[i], .logic = v[i] * 2, .tex = (uint32_t)i};
            frame_log_add(&l, &r);
            over[0] += v[i] > 17.5f; over[1] += v[i] > 20; over[2] += v[i] > 25; over[3] += v[i] > 34;
        }
        const FrameHalf* h = frame_log_turn(&l);
        const FrameRec later = {.count = 9999, .ms = 1000}; frame_log_add(&l, &later);       /* must not change what is being read */
        checks++; if (h->n != (unsigned)n || memcmp(h->over, over, sizeof over)) fails++;
        qsort(v, (size_t)n, sizeof *v, cmp);
        for (int i = 0; i < (int)FRAME_WORST; i++) { checks++; if (h->worst[i].ms != (i < n ? v[i] : 0) || h->worst[i].logic != 2 * h->worst[i].ms || h->worst[i].count != h->worst[i].tex) fails++; }
        frame_log_turn(&l);
    }
    printf("frame_log: %u checks, %u failed\n", checks, fails);
    return fails != 0;
}
