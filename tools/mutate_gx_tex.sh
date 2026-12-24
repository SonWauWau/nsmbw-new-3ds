#!/bin/sh
# Mutation check of test_wii_gx_tex.c: builds the test with one deliberate bug in wii_gx.c's PICA texture formats
# each and expects it to FAIL on every one (a crash counts as caught). Mutants that change the encoder and the
# reader the same way (round trip still exact) can only be caught by the tex3ds comparison. ~2 s per mutant.
#   sh tools/mutate_gx_tex.sh
cd "$(dirname "$0")/.." || exit 1
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT
caught=0; missed=0
mutant() {   # name sed-expression (applied to wii_gx.c)
    cp wii_gx.c wii_gx_texfast.h wii_gx.h test_wii_gx_tex.c "$T"/
    before=$(md5sum "$T/wii_gx.c")
    sed -i "$2" "$T/wii_gx.c"
    if [ "$before" = "$(md5sum "$T/wii_gx.c")" ]; then echo "ANCHOR MISSING: $1"; missed=$((missed + 1)); return; fi
    if ! cc -std=gnu11 -O1 -fsanitize=address -o "$T/t" "$T/wii_gx.c" "$T/test_wii_gx_tex.c" -lm 2>"$T/err"; then
        echo "BUILD FAILED: $1"; cat "$T/err"; missed=$((missed + 1)); return
    fi
    if "$T/t" "$T" >"$T/out" 2>&1; then
        echo "MISSED: $1"; missed=$((missed + 1))
    else
        echo "caught: $1 ($(grep -m1 -o 'FAIL: .*\|AddressSanitizer: [a-z-]*' "$T/out" | head -1 | cut -c1-110))"; caught=$((caught + 1))
    fi
}
mutant 'L4 without the opaque condition'       's#if (!not_grey \&\& !bad4_rgb \&\& !not_opaque) return WII_PICA_TEX_L4;#if (!not_grey \&\& !bad4_rgb) return WII_PICA_TEX_L4;#'
mutant '5-bit test as 4-bit'                   's#bad5_rb |= ((r \& 7) ^ (r >> 5)) | ((b \& 7) ^ (b >> 5));#bad5_rb |= ((r \& 15) ^ (r >> 4)) | ((b \& 15) ^ (b >> 4));#'
mutant '1-bit alpha test lets 254 through'     's#not_abin |= (a + 1) \& 0xFE;#not_abin |= (a + 2) \& 0xFC;#'
mutant 'RGBA4 tried before RGBA5551'           's#    if (!not_abin \&\& !bad5_rb \&\& !bad5_g) return WII_PICA_TEX_RGBA5551;#    if (!bad4_rgb \&\& !bad4_a) return WII_PICA_TEX_RGBA4;\n    if (!not_abin \&\& !bad5_rb \&\& !bad5_g) return WII_PICA_TEX_RGBA5551;#'
mutant 'RGB565 green stored with 5 bits'       's#v = (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3); goto u16;#v = (r >> 3) << 11 | (g >> 3) << 6 | (b >> 3); goto u16;#'
mutant 'padding repeats row 0, not the last'   '/^void wii_gx_tile(/,/^}/s#const uint8_t\* row = lin + (size_t)(y < ih ? y : ih - 1) \* iw \* 4;#const uint8_t* row = lin + (size_t)(y < ih ? y : 0) * iw * 4;#'
mutant 'mean not rounded'                      's#avg\[k\] = n ? (uint8_t)((sum\[k\] + n / 2) / n) : 255;#avg[k] = n ? (uint8_t)(sum[k] / n) : 255;#'
mutant 'L4 nibbles swapped (both ways)'        's#tiled\[i >> 1\] |= (uint8_t)((r >> 4) << ((i \& 1) \* 4));#tiled[i >> 1] |= (uint8_t)((r >> 4) << ((~i \& 1) * 4));#;s#x4((d\[i >> 1\] >> ((i \& 1) \* 4)) \& 15)#x4((d[i >> 1] >> ((~i \& 1) * 4)) \& 15)#'
mutant 'RGB8 stored R,G,B (both ways)'         's#tiled\[i \* 3\] = (uint8_t)b; tiled\[i \* 3 + 1\] = (uint8_t)g; tiled\[i \* 3 + 2\] = (uint8_t)r;#tiled[i * 3] = (uint8_t)r; tiled[i * 3 + 1] = (uint8_t)g; tiled[i * 3 + 2] = (uint8_t)b;#;s#o\[0\] = d\[i \* 3 + 2\]; o\[1\] = d\[i \* 3 + 1\]; o\[2\] = d\[i \* 3\];#o[0] = d[i * 3]; o[1] = d[i * 3 + 1]; o[2] = d[i * 3 + 2];#'
mutant 'LA8 bytes L,A (both ways)'             's#tiled\[i \* 2\] = (uint8_t)a; tiled\[i \* 2 + 1\] = (uint8_t)r;#tiled[i * 2] = (uint8_t)r; tiled[i * 2 + 1] = (uint8_t)a;#;s#o\[0\] = o\[1\] = o\[2\] = d\[i \* 2 + 1\]; o\[3\] = d\[i \* 2\];#o[0] = o[1] = o[2] = d[i * 2]; o[3] = d[i * 2 + 1];#'
mutant 'rows not flipped (all formats)'        's#const unsigned my = h - 1 - y; #const unsigned my = y; #'
mutant 'RGBA5551 alpha bit inverted (both ways)' 's#(b >> 3) << 1 | (a >> 7); goto u16;#(b >> 3) << 1 | ((a >> 7) ^ 1); goto u16;#;s#o\[3\] = (v \& 1) ? 255 : 0; return;#o[3] = (v \& 1) ? 0 : 255; return;#'
mutant 'L4 buffer not cleared'                 's#if (fmt == WII_PICA_TEX_L4) memset(tiled, 0, (size_t)w \* h / 2);#if (0) memset(tiled, 0, (size_t)w * h / 2);#'
echo "$caught caught, $missed missed"
[ "$missed" -eq 0 ]
