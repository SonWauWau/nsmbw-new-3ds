#include "wii_trace.h"
#include <string.h>

const char* wii_trace_names[WII_TRACE_MAX];
unsigned    wii_trace_depth;
unsigned long long wii_trace_calls;
unsigned long long wii_trace_log_calls;
unsigned    wii_trace_max_depth;
const char* wii_trace_deepest[WII_TRACE_MAX];

void wii_trace_new_max(void)
{
    unsigned n = wii_trace_depth < WII_TRACE_MAX ? wii_trace_depth : WII_TRACE_MAX;
    wii_trace_max_depth = wii_trace_depth;
    memcpy(wii_trace_deepest, wii_trace_names, n * sizeof wii_trace_names[0]);
}

void wii_trace_log(const char* name)
{
    unsigned d = wii_trace_depth > 40 ? 40 : wii_trace_depth;
    if (strncmp(name, "__imp__", 7) == 0) name += 7;
    printf("call %*s%s\n", (int)(d * 2), "", name);
    wii_trace_log_calls--;
}

static void default_r1_hook(const char* name, uint32_t in, uint32_t out)
{
    if (strncmp(name, "__imp__", 7) == 0) name += 7;
    printf("       r1 not restored: %s returned with r1=%08X, entered with %08X\n", name, out, in);
}
void (*wii_trace_r1_hook)(const char* name, uint32_t r1_in, uint32_t r1_out) = default_r1_hook;

#define R1_SEEN_MAX 256
static const char* g_r1_seen[R1_SEEN_MAX];
static unsigned g_r1_seen_n;

void wii_trace_r1_mismatch(const char* name, uint32_t r1_in, uint32_t r1_out)
{
    unsigned i;
    for (i = 0; i < g_r1_seen_n; i++) if (g_r1_seen[i] == name) return;   /* names are __func__ literals */
    if (g_r1_seen_n < R1_SEEN_MAX) g_r1_seen[g_r1_seen_n++] = name;
    if (wii_trace_r1_hook) wii_trace_r1_hook(name, r1_in, r1_out);
}

const char* wii_trace_frame(unsigned i)
{
    unsigned idx;
    const char* n;
    if (i >= wii_trace_depth) return "?";
    idx = wii_trace_depth - 1 - i;
    if (idx >= WII_TRACE_MAX || !wii_trace_names[idx]) return "?";
    n = wii_trace_names[idx];
    if (strncmp(n, "__imp__", 7) == 0) n += 7;
    return n;
}

char* wii_trace_chain(char* buf, unsigned buflen, unsigned max_frames)
{
    unsigned i, used = 0;
    if (!buflen) return buf;
    buf[0] = 0;
    if (wii_trace_depth == 0) { strncpy(buf, "(no guest frame)", buflen - 1); buf[buflen - 1] = 0; return buf; }
    for (i = 0; i < max_frames && i < wii_trace_depth; i++) {
        const char* n = wii_trace_frame(i);
        size_t need = strlen(n) + (i ? 4 : 0);
        if (used + need + 1 > buflen) break;
        if (i) { memcpy(buf + used, " <- ", 4); used += 4; }
        memcpy(buf + used, n, strlen(n)); used += (unsigned)strlen(n);
        buf[used] = 0;
    }
    return buf;
}

void wii_trace_print(FILE* f, unsigned max_frames)
{
    unsigned i;
    fprintf(f, "guest call stack (depth %u, innermost first):\n", wii_trace_depth);
    for (i = 0; i < max_frames && i < wii_trace_depth; i++)
        fprintf(f, "  #%-3u %s\n", i, wii_trace_frame(i));
    if (wii_trace_depth > max_frames) fprintf(f, "  ... %u more\n", wii_trace_depth - max_frames);
}
