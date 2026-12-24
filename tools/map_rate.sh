#!/bin/sh
# game frames/s (two GXDrawDones each; retraces/s can be more) on the world map: retraces 240-840 after its stage marker (azahar_args_20/23/24 runs), and the frame parts of the last
# report that lies wholly inside. By scene, not by a fixed retrace: loading takes more or fewer retraces from build to build.
# tools/map_rate.sh NAME ...  (build/3ds_log_NAME.txt)
cd "$(dirname "$0")/.." || exit 1
for n in "$@"; do
  L=build/3ds_log_$n.txt
  s=$(sed -n 's/^stage 1 (worldSelectMapGuide) at retrace \([0-9]*\).*/\1/p' $L | head -1); [ -n "$s" ] || { echo "$n: no map"; continue; }
  sed -n 's/.*retrace \([0-9]*\) t .* s: \([0-9.]*\) vi.s \([0-9.]*\) draws.*/\1 \2 \3/p' $L | awk -v n=$n -v s=$s '$1>=s+300&&$1<=s+840&&$2>0{t+=1/$2;g+=$3/2/$2;c++; if(!m||$3/2<m)m=$3/2; v+=1/$2} END{if(c)printf "%s: map (from retrace %d) %.1f game frames/s, slowest second %.1f (retraces/s %.1f, %d values)\n",n,s,g/t,m,c/v,c}'
  grep "retrace [0-9]*, \(GX thread (core 2)\|game frames\|time split\)" $L | awk -v s=$s '{r=$3+0; if (r>=s+640 && r<=s+1240) print}' | head -3 | cut -d, -f2- | cut -c1-330
done
