/*
 * wii_launcher.h - the launcher body (wii_launcher.cpp) callable from a platform main.
 *   host: wii_launcher.cpp's own main() calls wii_launcher_main.
 *   3DS:  3ds/launcher/source/main.c (console, SD paths, fixed argv) calls it on the main thread, which becomes
 *         the guest boot fiber; it does not return (every stop goes through wii_launcher_exit_hook).
 */
#ifndef WII_LAUNCHER_H
#define WII_LAUNCHER_H
#ifdef __cplusplus
extern "C" {
#endif
int wii_launcher_main(int argc, char** argv);
/* Called at every guest VI retrace on the running guest fiber (heartbeat, buttons). May call wii_launcher_stop. */
extern void (*wii_launcher_retrace_hook)(unsigned count);
/* Called by every stop after the summary is printed; must not return. NULL: _Exit(code). */
extern void (*wii_launcher_exit_hook)(int code);
/* Stops the run like any other stop: stack, registers, threads, summary, then the exit hook. */
void wii_launcher_stop(int code, const char* why);
/* hardware (MMIO) accesses so far, every one through the hooks (mostly the GX write-gather pipe) */
unsigned long long wii_launcher_hw_accesses(void);
/* GX backend (wii_gx.h): if set before wii_launcher_main, every drained GP stream goes through wii_gx_run into it
 * (3DS: citro3d, 3ds/launcher/source/gx_citro.c). Texture cache budget in bytes. */
struct WiiGxBackend;
extern const struct WiiGxBackend* wii_launcher_gx_backend;
extern unsigned long wii_launcher_gx_tex_budget;
#ifdef __cplusplus
}
#endif
#endif
