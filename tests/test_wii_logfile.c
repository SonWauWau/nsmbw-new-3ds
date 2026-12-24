/* test_wii_logfile.c - wii_logfile.c with its thread on the host: text of two threads goes into a file of a fixed size, nothing is
 * lost or mixed up, the start is kept, the newest text is there after the file went round (put in order by tools/log_unwrap.py,
 * run by test_wii_logfile.sh), sync means "in the file", a slow card does not hold up the caller.
 * What it does NOT check: the 3DS (FSFILE_SetSize, what the card does). */
#define _POSIX_C_SOURCE 200809L
#include "wii_logfile.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
static int fails; static unsigned long checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static double ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static char* slurp(const char* p, long* n) { FILE* f = fopen(p, "rb"); if (!f) return NULL; fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f); char* b = malloc((size_t)*n + 1); *n = (long)fread(b, 1, (size_t)*n, f); b[*n] = 0; fclose(f); return b; }
static int lines_of;
static void* writer(void* a)
{
    const char* who = a; unsigned r = (unsigned)who[0]; char b[256];
    for (int i = 0; i < lines_of; i++) {
        r = r * 1103515245u + 12345u;
        int n = snprintf(b, sizeof b, "%s %07d ", who, i);
        const int k = (int)(r >> 16) % 90; memset(b + n, '.', (size_t)k); n += k; b[n++] = '\n';
        wii_logfile_put(b, (size_t)n);
    }
    return NULL;
}
int main(int argc, char** argv)
{
    const char* dir = argc > 1 ? argv[1] : "/tmp"; char path[512], big[512]; long n; struct stat st;
    snprintf(path, sizeof path, "%s/log_a.txt", dir); snprintf(big, sizeof big, "%s/log_b.txt", dir);
    /* the places */
    WiiLogPlace p = {100, 30, 0, 0}; uint32_t k; unsigned long total = 0; int bad = 0;
    for (int i = 0; i < 1000; i++) { const uint32_t w = 1 + (uint32_t)(i * 7 % 40), a = wii_logplace_next(&p, w, &k); total += k; if (!k || k > w || a + k > 100 || (p.rounds && a < 30)) bad++; }
    CHECK(!bad && p.rounds == (total - 100 + 69) / 70, "places: %d bad, %u rounds, %lu bytes", bad, p.rounds, total);
    /* a new file; an old text in it must be gone */
    remove(path);
    CHECK(!wii_logfile_open(path, 40000, 8000, 4096), "open");
    CHECK(wii_logfile_stats()->grown == 40000 && !stat(path, &st) && st.st_size == 40000, "size %ld, grown %u", (long)st.st_size, wii_logfile_stats()->grown);
    CHECK(wii_logfile_open(path, 40000, 8000, 4096) < 0, "opened twice");
    wii_logfile_put("first line\n", 11); wii_logfile_put("second", 6);
    CHECK(!wii_logfile_sync(2000), "sync");
    char* b = slurp(path, &n);
    CHECK(n == 40000 && !memcmp(b, "first line\nsecond\n\n", 19) && strspn(b + 17, "\n") == 40000 - 17, "in the file after sync"); free(b);
    wii_logfile_close();
    CHECK(!wii_logfile_open(path, 20000, 8000, 4096) && wii_logfile_stats()->grown == 0 && wii_logfile_stats()->size == 40000, "the same file again: %u bytes, grown %u", wii_logfile_stats()->size, wii_logfile_stats()->grown);
    b = slurp(path, &n); CHECK(strspn(b, "\n") == 40000, "the last run's text is still there"); free(b);
    /* a slow card: put returns at once, nothing is lost */
    wii_logfile_test_ms = 300;
    wii_logfile_put("x\n", 2); const double t0 = ms(); double worst = 0;
    for (int i = 0; i < 200; i++) { const double t = ms(); wii_logfile_put("0123456789\n", 11); if (ms() - t > worst) worst = ms() - t; struct timespec q = {0, 1000000}; nanosleep(&q, NULL); }
    CHECK(worst < 50, "a put took %.0f ms with a slow card", worst); CHECK(ms() - t0 < 3000, "too slow");
    CHECK(wii_logfile_sync(1) == -1, "sync in 1 ms with a slow card"); CHECK(!wii_logfile_sync(5000), "sync at last");
    CHECK(wii_logfile_stats()->lost == 0, "lost %llu", (unsigned long long)wii_logfile_stats()->lost);
    wii_logfile_test_ms = 0;
    wii_logfile_close();
    /* two writers, much more text than the file holds: test_wii_logfile.sh looks at it after log_unwrap.py */
    FILE* f = fopen(big, "wb"); for (int i = 0; i < 1500000; i++) fputc('o', f); fclose(f);
    CHECK(!wii_logfile_open(big, 100000, 20000, 16384) && wii_logfile_stats()->size == WII_LOGFILE_MOST, "a long file is cut to %u", wii_logfile_stats()->size);
    wii_logfile_close();
    remove(big);
    CHECK(!wii_logfile_open(big, 100000, 20000, 16384), "open");
    { char t[128]; const int m = snprintf(t, sizeof t, "log.txt: %u bytes, the first %u are kept\n", 100000u, 20000u); wii_logfile_put(t, (size_t)m); }
    lines_of = 20000; pthread_t t1, t2;
    pthread_create(&t1, NULL, writer, "A"); pthread_create(&t2, NULL, writer, "B"); pthread_join(t1, NULL); pthread_join(t2, NULL);
    CHECK(!wii_logfile_sync(5000), "sync");
    const WiiLogfileStats* s = wii_logfile_stats();
    CHECK(s->lost == 0 && s->rounds > 10 && s->bytes > 1500000, "lost %llu, %u rounds, %llu bytes", (unsigned long long)s->lost, s->rounds, (unsigned long long)s->bytes);
    printf("wii_logfile: %lu checks, %d failed; %llu bytes in %u writes, %u rounds, longest write %.1f ms, a put with a slow card at most %.1f ms\n",
           checks, fails, (unsigned long long)s->bytes, s->writes, s->rounds, s->max_ms, worst);
    wii_logfile_close();
    return fails != 0;
}
