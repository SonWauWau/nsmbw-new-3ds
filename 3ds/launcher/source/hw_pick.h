/* hw_pick.h - small decisions of the 3DS launcher about the CPU mode, pure so the host can test them (test_3ds_pad.c). */
#ifndef HW_PICK_H
#define HW_PICK_H

/* CPU mode test: the median time per retrace of each mode (robust against a loading hitch in one slice), the fastest
 * stays; within 3 % of it the first of 804 MHz + L2, 804 MHz, 268 MHz + L2, 268 MHz wins. */
#define HW_MODES 4
static inline double hw_median(double* v, int n)          /* sorts v */
{
    for (int i = 1; i < n; i++) { const double x = v[i]; int k = i; while (k > 0 && v[k - 1] > x) { v[k] = v[k - 1]; k--; } v[k] = x; }
    return n <= 0 ? 0.0 : n & 1 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}
static inline int hw_pick_mode(const double med[HW_MODES], const int usable[HW_MODES])   /* -1: none usable */
{
    static const int pref[HW_MODES] = { 3, 1, 2, 0 };     /* bit 0 = 804 MHz, bit 1 = L2 */
    double best = 0;
    for (int m = 0; m < HW_MODES; m++) if (usable[m] && med[m] > 0 && (best == 0 || med[m] < best)) best = med[m];
    if (best == 0) return -1;
    for (int i = 0; i < HW_MODES; i++) { const int m = pref[i]; if (usable[m] && med[m] > 0 && med[m] <= best * 1.03) return m; }
    return -1;
}

/* The mode is looked after while the game runs (hardware run 8: wauwau switched clock and L2 cache in Rosalina's menu, whose
 * entries turn OFF what the launcher had turned on: the game ran at a fifth of its speed). loop / mem: speeds now, loop0 / mem0:
 * right after the mode was set. 1: it is slower than that by far more than measuring errors explain. */
static inline int hw_mode_lost(double loop, double mem, double loop0, double mem0)
{
    return (loop0 > 0 && loop < 0.6 * loop0) || (mem0 > 0 && mem < 0.5 * mem0);
}
#endif
