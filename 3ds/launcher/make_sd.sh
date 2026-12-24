#!/bin/sh
# Copies wauwau's OWN game files into <SD root>/nsmbw/ for the 3DS launcher (layout: 3ds/launcher/source/main.c).
#   3ds/launcher/make_sd.sh <SD root or Azahar's sdmc folder>
# e.g. Azahar on Windows (WSL path): /mnt/c/Users/<you>/AppData/Roaming/Azahar/sdmc   (check it exists first)
# Copies: main.dol, private_disc -> disc, private_rels -> rels, private_nand -> nand, private_saves -> saves.
# Replaces only those five entries inside <SD root>/nsmbw/; log.txt and args.txt there are kept.
# Game data: never upload or share the result.
cd "$(dirname "$0")/../.." || exit 1
SRC=${SRC:-.}
T=$1
[ -n "$T" ] && [ -d "$T" ] || { echo "usage: $0 <existing SD root folder>"; exit 1; }
for f in main.dol private_disc/sys/fst.bin private_rels/modules.toml private_nand/shared2/sys/SYSCONF; do
  [ -f "$SRC/$f" ] || { echo "missing $SRC/$f (see HANDOFF.md: disc_import.py / rel_prelink / nand_import.py)"; exit 1; }
done
D=$T/nsmbw
mkdir -p "$D" || exit 1
cp "$SRC/main.dol" "$D/main.dol" || exit 1
for p in disc:private_disc rels:private_rels nand:private_nand saves:private_saves; do
  dst=${p%%:*}; src=${p#*:}
  rm -rf "${D:?}/$dst"
  if [ -d "$SRC/$src" ]; then cp -r "$SRC/$src" "$D/$dst" || exit 1; else mkdir -p "$D/$dst"; fi
done
echo "copied to $D: main.dol disc rels nand saves ($(du -sh "$D" | cut -f1))"
