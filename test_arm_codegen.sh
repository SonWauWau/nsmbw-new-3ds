#!/bin/sh
# What devkitARM's compiler makes of the guest RAM accesses in wii_fast.h (nearly every access of the recompiled game goes through
# them). Found 2026-12-22: a packed struct compiled to four single byte accesses + shifts (8 instructions instead of ldr + rev).
#  1. a 4 / 2 byte load or store is ONE memory access, no ldrb / strb;
#  2. two neighbouring accesses are never merged into ldrd / strd / ldm / stm / vldr / vstr: those fault on addresses that are not
#     a multiple of 4, and the game has such addresses (tools: a WII_FAST_CHECK build prints them as FAST-ODD);
#  3. (mutants) the packed struct fails 1, plain uint32_t fails 2 - so the test can tell.
# Skipped without devkitARM.
cd "$(dirname "$0")" || exit 1
. ./devkit_env.sh >/dev/null 2>&1
P=$DEVKITARM/bin/arm-none-eabi-
[ -x "${P}g++" ] || { echo "SKIP: no devkitARM"; exit 0; }
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cat > $T/a.cpp <<'C'
#include "wii_fast.h"
uint32_t l32(uint32_t a) { return wii_f_ld32(a); }
uint32_t l16(uint32_t a) { return wii_f_ld16(a); }
uint64_t l64(uint32_t a) { return wii_f_ld64(a); }
void s32(uint32_t a, uint32_t v) { wii_f_st32(a, v); }
void s16(uint32_t a, uint32_t v) { wii_f_st16(a, (uint16_t)v); }
void s64(uint32_t a, uint64_t v) { wii_f_st64(a, v); }
void cpy(uint32_t a, uint32_t b) { uint32_t x = wii_f_ld32(b), y = wii_f_ld32(b + 4), z = wii_f_ld32(b + 8), w = wii_f_ld32(b + 12);
                                   wii_f_st32(a, x); wii_f_st32(a + 4, y); wii_f_st32(a + 8, z); wii_f_st32(a + 12, w); }
double lfs(uint32_t a) { return wii_f_s2d(wii_f_ld32(a)); }
double lfd(uint32_t a) { return wii_bits_f64(wii_f_ld64(a)); }
void stfs(uint32_t a, double d) { wii_f_st32(a, wii_f_d2s(d)); }
C
ARCH="-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft"      # as 3ds/launcher/build_3ds.sh (checked below)
grep -q "^ARCH=\"$ARCH\"" 3ds/launcher/build_3ds.sh || { echo "FAIL: build_3ds.sh uses other machine options than this test"; exit 1; }
count() { # header folder -> "bytes merged"
  ${P}g++ -std=c++20 -O2 -w -fno-strict-aliasing -mword-relocations -ffunction-sections $ARCH -D__3DS__ -DWII_PS_FAST_MADD -DWII_FLAT_RAM -I "$1" -I . -S -o $T/a.s $T/a.cpp || { echo "compile failed"; return; }
  # push / pop and the literal pool are no guest accesses
  b=$(grep -cE '^[[:space:]]+(ldrb|strb|ldrsb)[[:space:]]' $T/a.s)
  m=$(grep -E '^[[:space:]]+(ldrd|strd|ldm|stm|vldr|vstr|vldm|vstm)' $T/a.s | grep -cvE '\[(sp|pc)|\.L')
  echo "$b $m"
}
fail=0
r=$(count .); [ "$r" = "0 0" ] && echo "ok: 4 and 2 byte accesses are single instructions, none merged" || { echo "FAIL: byte accesses / merged accesses: $r"; fail=1; }
mkdir $T/m1 $T/m2
sed 's/^typedef uint16_t WiiU16.*/&\nstruct WP16 { uint16_t v; } __attribute__((packed, may_alias));/; s/^typedef uint32_t WiiU32.*/&\nstruct WP32 { uint32_t v; } __attribute__((packed, may_alias));/;
     s/\*(const WiiU\([0-9]*\)\*)WII_FLAT_PTR(a)/((const WP\1*)WII_FLAT_PTR(a))->v/; s/\*(WiiU\([0-9]*\)\*)WII_FLAT_PTR(a)/((WP\1*)WII_FLAT_PTR(a))->v/' wii_fast.h > $T/m1/wii_fast.h
sed 's/__attribute__((aligned(1), may_alias))/__attribute__((may_alias))/' wii_fast.h > $T/m2/wii_fast.h
sed -i 's/"wii_fast.h"/<wii_fast.h>/' $T/a.cpp
r=$(count $T/m1); case "$r" in "0 "*|comp*) echo "FAIL: the packed-struct mutant was not noticed ($r)"; fail=1;; *) echo "ok: packed struct noticed ($r)";; esac
r=$(count $T/m2); case "$r" in *" 0"|comp*) echo "FAIL: the aligned mutant was not noticed ($r)"; fail=1;; *) echo "ok: aligned accesses noticed ($r)";; esac
# wii_words.h: the ldm / stm loops are still there when the caller does not look at anything but memory (2026-12-22: GCC dropped
# the zeroing loop, an asm without volatile whose outputs nobody used)
cat > $T/w.c <<'C'
#include <wii_words.h>
extern uint32_t g[400];
void zero(void) { wii_words_zero(g, 376); }
int same(void) { return wii_words_same(g, g + 200, 45); }
unsigned diff(unsigned i) { return wii_vec4_diff(g, g + 200, i, 23); }
uint32_t hash(void) { return wii_words_hash(1, g, 40); }
C
loops() { ${P}gcc -std=gnu11 -O2 -w $ARCH -I "$1" -S -o $T/w.s $T/w.c && echo "$(grep -cE '(^|[[:space:]])ldm(ia)?[[:space:]]' $T/w.s) $(grep -cE '(^|[[:space:]])stm(ia)?[[:space:]]' $T/w.s)"; }
r=$(loops .); [ "$r" = "5 1" ] && echo "ok: the word-block loops are in the code (ldm, stm: $r)" || { echo "FAIL: word-block loops missing (ldm, stm: $r)"; fail=1; }
mkdir $T/m3; sed 's/__asm__ __volatile__/__asm__/' wii_words.h > $T/m3/wii_words.h
r=$(loops $T/m3); [ "$r" != "5 1" ] && echo "ok: a loop the compiler may drop is noticed (ldm, stm: $r)" || { echo "FAIL: the mutant without volatile was not noticed"; fail=1; }
exit $fail
