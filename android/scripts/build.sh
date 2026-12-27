#!/bin/bash
# android/scripts/build.sh [runtime|game|all]: libmain.so (the runtime) and libmkwgame.so (the game's code, compiled from the C that
# prepare.sh wrote: an hour or more the first time, and only then). After a change of the runtime: android/scripts/build.sh runtime.
# RT_PGO=FILE.profdata: the runtime compiled with a profile (tools/build/build.py --rt-pgo; android/README.md).
. "$(dirname "$0")/env.sh"
WHAT=${1:-all} J=${J:-$(nproc)}
cd "$ROOT"
if [ "$WHAT" != game ]; then
    say "the runtime"
    mkdir -p "$W/obj-rt/rt"
    "$PY" android/scripts/embed.py "$W/obj-rt/rt/embed"
    "$PY" android/scripts/gen_native_patches.py "$W/generated/layout.json" "$W/obj-rt/rt/guest_native_patches.h"
    "$PY" tools/build/build.py --arch aarch64 --dist --runtime-only --exefs "$W/game/exefs" --out "$W/obj-rt" ${RT_PGO:+--rt-pgo "$RT_PGO"} --dry-run > "$W/obj-rt/dry.log"
    ninja -f "$W/obj-rt/build.ninja" -j "$J"
fi
if [ "$WHAT" != runtime ]; then
    say "the game's code"
    "$PY" tools/build/build.py --arch aarch64 --dist --gen "$W/generated" --exefs "$W/game/exefs" --out "$W/obj" --dry-run > "$W/obj.log"
    ninja -f "$W/obj/build.ninja" -j "$J" "$W"/obj/lib{main,subsdk0,subsdk1,sdk}.a
    "$PY" android/scripts/game_lib.py "$W"
fi
ls -la build/dist/linux-aarch64/libmain.so; [ ! -f "$W/libmkwgame.so" ] || ls -la "$W/libmkwgame.so"
