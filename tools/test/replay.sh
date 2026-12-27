#!/usr/bin/env bash
# Replay test without the game: a capture (MKW_CAPTURE, runtime/gfx/cap) replayed serially and with MKW_REPLAY_PAR,
# each present saved as PNG and the two compared with tools/imagen/dircmp.py. Seconds per run instead of a run to the
# race (CONTRIBUTING.md, back end changes). A capture with the game's images (CAPTURE_DIR/ref) is compared with them too;
# one of a game in HDR (race4pl) comes out grey beside them, for the replay saves the HDR10 picture's bytes as they are.
# Extra MKW_* pass through to both replays; MODES chooses what is replayed; REPEAT=N replays chunked N more times.
# Usage: tools/test/replay.sh CAPTURE_DIR [NAME]   (CAPTURE_DIR holds capture.zst; output in CAPTURE_DIR/NAME/)
set -euo pipefail
cd "$(dirname "$0")/../.."
cap=${1:?usage: replay.sh CAPTURE_DIR [NAME]} name=${2:-t}
out=$cap/$name bin=${REPLAY_BIN:-build/mkw}   # another binary: replay_ab.py --bin-b
# The package's runtime has no game code beside it: it stopped with "game files are not set up" (25/12/2026, twice)
case $bin in */dist/*) echo "${0##*/}: $bin is the package's runtime, without the game's code: a replay needs a full build (in a worktree, tools/build/wt.py game)" >&2; exit 1 ;; esac
if [ "$bin" = build/mkw ] && [ -n "$(find runtime -newer build/mkw \( -name '*.c' -o -name '*.h' -o -name '*.cpp' \) -print -quit)" ]; then
  echo "${0##*/}: runtime/ is newer than build/mkw: build first" >&2; exit 1
fi
# Each replay holds the whole capture and its GPU memory (UMA: system RAM): ~8.2 GB at peak, serial or in chunks since
# released textures go with the parts sent (pt-ser/pt-par, 07/11/2026; before, chunked runs reached ~12 GB and one
# started with 8 GB free took the system out of memory). 8500 (the floor of every script) leaves ~1 GB; measured 24/11/2026 on build/cap/race: 7.6 GB peak (system MemAvailable drop).
tools/run/gpu_ok.sh || exit 1   # no run on a GPU left where the next fault can freeze the desktop
# The pre-submit checks stop the run before a fault reaches the GPU (vk_guard.c); MKW_GPU_GUARD=0 to measure without.
export MKW_GPU_GUARD=${MKW_GPU_GUARD:-1}
avail=$(tools/run/avail.sh --wait "${MIN_AVAIL:-8500}")   # WAIT_MEM=<min>: wait for it instead of refusing
[ "$avail" -ge "${MIN_AVAIL:-8500}" ] || { echo "replay.sh: only $avail MB available (need ${MIN_AVAIL:-8500}): not starting" >&2; exit 1; }
rm -rf "$out"; mkdir -p "$out"
# The picture's own settings, not this PC's: build/mkw.ini had textures at a quarter and a replay read "no loss" where full
# ones lost (26/12/2026). What the file still gives is said.
export MKW_TEX_QUALITY=${MKW_TEX_QUALITY:-full} MKW_FPCAM=${MKW_FPCAM:-0}
if [ -f build/mkw.ini ]; then
  ini=$(awk -F= '/^\[/ { on = $0 != "[launcher]" } on && /^[a-z_]+ *=/ { gsub(/ /, ""); if (!(("MKW_" toupper($1)) in ENVIRON)) printf " %s", $0 }' build/mkw.ini)
  [ -z "$ini" ] || echo "from mkw.ini:$ini"
fi
status=0
for mode in ${MODES:-serial par}; do
  par=0; [ "$mode" = par ] && par=1
  if ! JOB_MEM=${JOB_MEM:-12G} MKW_REPLAY_PAR=$par tools/run/job.sh run "replay-$mode" \
      "$bin" --replay "$cap" --out "$out/$mode" --tag f > "$out/$mode.log" 2>&1; then
    echo "$mode: FAILED ($out/$mode.log)"; grep -E "FATAL|fatal|validation" "$out/$mode.log" | head -5; status=1
  fi
  grep -E "^replay:|replay in chunks:" "$out/$mode.log" | cut -c1-260 || true
done
[ "${COMPARE:-1}" = 1 ] || exit $status   # COMPARE=0: the replays only (replay_ab.py compares its own)
# Against the game's own image of each frame (CAPTURE_DIR/ref, saved by the capture), then serial against chunked.
for mode in ${MODES:-serial par}; do
  if [ -d "$cap/ref" ] && [ -d "$out/$mode" ]; then
    echo "== $mode against the game"; uv run tools/imagen/dircmp.py "$cap/ref" "$out/$mode" --worst 3 --out "$out/cmp-ref-$mode"
  fi
done
if [ -d "$out/serial" ] && [ -d "$out/par" ]; then
  echo "== serial against par"; uv run tools/imagen/dircmp.py "$out/serial" "$out/par" --worst 3 --out "$out/cmp"
fi
# REPEAT=N: N more chunked replays, each against the serial one: a race between the recording threads shows in some
# of them only (the red frame: 1 of 60 race frames, img-par3).
for i in $(seq 1 "${REPEAT:-0}"); do
  JOB_MEM=${JOB_MEM:-12G} MKW_REPLAY_PAR=1 tools/run/job.sh run "replay-par$i" \
    "$bin" --replay "$cap" --out "$out/par$i" --tag f > "$out/par$i.log" 2>&1 || { echo "par$i: FAILED"; status=1; }
  echo "== serial against par$i: $(uv run tools/imagen/dircmp.py "$out/serial" "$out/par$i" --worst 1 | grep median)"
done
exit $status
