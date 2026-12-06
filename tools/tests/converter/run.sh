#!/bin/sh
# The converter (utils/pspconv) on a PC, without game files (from the reVC PSP
# port's test): mkgame.py makes a pretend GTA III folder (real layout, the
# repository's own textures, dummy animations), pspconv converts it for both
# PSP models, every texture size and sound choice, and check.py checks the
# output folder: the files that should be there (and not), textures
# converted, every .img (gta3, cuts, another) rebuilt with the other files
# unchanged, animations made ANPV, main.scm unchanged, gamefiles over the game's
# files, models made ready for the GE (checkdff.py decodes them and compares
# them with the originals), collision made compact, SFX.ADP. The same game as
# an ISO and a CSO is read back (checkiso.py) and compared with the folder.
#   usage: tools/tests/converter/run.sh
set -e
R=$(cd "$(dirname "$0")/../../.." && pwd)
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
cmake -S "$R/utils/pspconv" -B "$T/build" -DCMAKE_BUILD_TYPE=Release > "$T/cmake.log" 2>&1 || { cat "$T/cmake.log"; exit 1; }
cmake --build "$T/build" -j 4 > "$T/build.log" 2>&1 || { grep -E "error" "$T/build.log"; exit 1; }

c++ -std=c++17 -O2 -w -I"$R/utils/pspconv" "$R/tools/tests/anim/anpv.cpp" "$R/utils/pspconv/animconv.cpp" -o "$T/anpv"
python3 "$R/tools/tests/converter/mkgame.py" "$T/game" "$R"
n=0
for target in normal lite; do
	for size in original half quarter; do
		# (every sound choice, once per target)
		audio=$(echo "none sfx all" | cut -d' ' -f$((n % 3 + 1))); n=$((n + 1))
		# (16 colours on every other run, on both models)
		arg=""; [ $target = lite ] && arg=lite; [ $((n % 2)) = 0 ] && arg="$arg low"
		shrink=1; [ $size = half ] && shrink=2; [ $size = quarter ] && shrink=4
		out="$T/out-$target-$size"
		# (the models left in the PC format once)
		models=""; [ $n = 3 ] && models="--no-native-models"
		# (an SFX.RAW left from converting before, in different case: it goes)
		[ $audio != none ] && { mkdir -p "$out/AUDIO"; echo old > "$out/AUDIO/sfx.raw"; }
		"$T/build/pspconv" "$T/game" "$out" $arg --size $size --audio $audio $models --extras "$R/gamefiles" > "$T/log.txt" || { cat "$T/log.txt"; exit 1; }
		python3 "$R/tools/tests/converter/check.py" "$T/game" "$out" $target $audio $shrink "$T/anpv" $(case "$arg" in *low*) echo low;; esac) $([ -n "$models" ] && echo nomodels)
	done
done
# the same game as an ISO and a CSO (with a pretend EBOOT.PBP): checkiso.py
# reads them and compares every file with the folder of the same options
python3 "$R/tools/tests/converter/checkiso.py" pbp "$T/EBOOT.PBP"
for kind in iso cso; do
	"$T/build/pspconv" "$T/game" "$T/gta3.$kind" --eboot "$T/EBOOT.PBP" low --size half --audio sfx --extras "$R/gamefiles" > "$T/log-$kind.txt" || { cat "$T/log-$kind.txt"; exit 1; }
	[ -e "$T/gta3.$kind.files" ] && { echo "FAIL: the $kind's work folder is still there"; exit 1; }
	python3 "$R/tools/tests/converter/checkiso.py" $kind "$T/gta3.$kind" "$T/out-normal-half" "$T/EBOOT.PBP"
done
echo "last log:"; sed 's/^/  /' "$T/log.txt" | tr '\r' '\n' | grep -v '^ *[0-9]*%$'
# refuses an output folder inside the game folder
if "$T/build/pspconv" "$T/game" "$T/game/out" > "$T/log.txt"; then echo "FAIL: output inside the game folder accepted"; exit 1; fi
grep -q "can't be the game folder or inside it" "$T/log.txt" && echo "ok: output inside the game folder refused"
