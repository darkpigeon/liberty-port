#!/bin/sh
# Round trip of the delta-compressed animations (ANIM_DELTA_COMPRESSION), on
# a PC, without game files (from the reVC PSP port's test): mkifp.py writes a
# synthetic .ifp, which is
#  - encoded the way CAnimManager::LoadAnimFile does it for a PC file, and
#  - converted to ANPV by the converter (utils/pspconv/animconv.cpp),
# then both are decoded with the game's CAnimBlendPlayer and compared with
# the source key frames.  usage: tools/tests/anim/run.sh [seed]
set -e
R=$(cd "$(dirname "$0")/../../.." && pwd)
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
INC=""
for d in $(find "$R/src" -type d); do INC="$INC -I$d"; done
mkdir -p "$T/stub"; for h in pspkernel pspthreadman pspfpu; do echo '#pragma once' > "$T/stub/$h.h"; done
for lite in "-DPSP_LITE" ""; do
c++ -std=gnu++17 -O1 -w -DPSP $lite -DRW_PSP -DLIBRW -DNDEBUG \
	-I"$R" -I"$R/vendor/librw" -I"$R/vendor/librw/src" -I"$T/stub" $INC \
	"$R/tools/tests/anim/tanim.cpp" "$R/src/animation/AnimBlendSequence.cpp" "$R/src/math/Quaternion.cpp" -o "$T/tanim${lite:+-lite}"
done
c++ -std=c++17 -O2 -w -I"$R/utils/pspconv" "$R/tools/tests/anim/anpv.cpp" "$R/utils/pspconv/animconv.cpp" -o "$T/anpv"
python3 "$R/tools/tests/anim/mkifp.py" "$T/a.ifp" "$T/a.txt" "${1:-1}"
"$T/anpv" "$T/a.ifp" "$T/a.anpv"
for b in tanim-lite tanim; do
	echo "$b, encoded while loading:"; "$T/$b" "$T/a.ifp" "$T/a.txt"
	echo "$b, converter's ANPV:"; "$T/$b" "$T/a.anpv" "$T/a.txt"
done
