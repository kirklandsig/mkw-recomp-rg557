#!/usr/bin/env bash
# The start screen alone on a virtual X display: reproduces launcher bugs (a crash on resize, a key that does not
# bind) without the player's desktop. Without --launcher a dev build starts the game, and with WAYLAND_DISPLAY set SDL
# opens on the real desktop whatever DISPLAY says (#1099: the first try ran the game on the desktop for 60 s).
# Steps: Xvfb on a free display, mkw --launcher on it (x11 forced), then RESIZE window sizes 0.3 s apart (each
# settles long enough for a font rebuild), the xdotool KEYS and the CLICKS (window pixels, with a second after each;
# among them, a key's name presses it, "+N" waits N seconds and "shot" saves the screen as LOG's name .1.png, .2.png...), and it says how the launcher ended: still
# running, its exit code, the assert or FATAL line. MKW_* in the environment pass through (MKW_SHELL=native for the new
# screen).
# Usage: tools/test/launcher_xvfb.sh [--mkw PATH] [--resize N] [--keys "Tab Return"] [--clicks "shot 120,300 shot"]
#                                    [--wait S] [--secs S] [--out LOG]     (--wait: seconds left running at the end, 2)
set -euo pipefail
cd "$(dirname "$0")/../.."
mkw=build/mkw resize=0 keys="" clicks="" wait=2 secs=60 out=scratchpad/launcher_xvfb.log
while [ $# -gt 0 ]; do
  case $1 in
    --mkw) mkw=$2; shift 2 ;;
    --resize) resize=$2; shift 2 ;;
    --keys) keys=$2; shift 2 ;;
    --clicks) clicks=$2; shift 2 ;;
    --wait) wait=$2; shift 2 ;;
    --secs) secs=$2; shift 2 ;;
    --out) out=$2; shift 2 ;;
    *) echo "usage: ${0##*/} [--mkw PATH] [--resize N] [--keys KEYS] [--clicks CLICKS] [--wait S] [--secs S] [--out LOG]" >&2; exit 2 ;;
  esac
done
for t in Xvfb xdotool; do command -v $t >/dev/null || { echo "${0##*/}: needs $t" >&2; exit 2; }; done
[ -x "$mkw" ] || { echo "${0##*/}: no executable $mkw" >&2; exit 2; }
mkdir -p "$(dirname "$out")"

# Xvfb takes a free display itself and says which: two of these started together looked for one and shared it
said=${out%.log}.display
: >"$said"
Xvfb -displayfd 3 -screen 0 2560x1440x24 3>"$said" >/dev/null 2>&1 &
xp=$!
trap 'kill "$xp" 2>/dev/null || true; rm -f "$said"' EXIT
for _ in $(seq 50); do [ -s "$said" ] && break; sleep 0.1; done
[ -s "$said" ] || { echo "${0##*/}: Xvfb did not start" >&2; exit 1; }
D=:$(tr -d '[:space:]' <"$said")
for _ in $(seq 50); do DISPLAY=$D xdotool getdisplaygeometry >/dev/null 2>&1 && break; sleep 0.1; done

# Under the job runner, with its memory cap: Play in there starts the game, 8 GB, and run in the caller's own cgroup it
# filled the RAM and took the terminal down (26/12/2026).
env -u WAYLAND_DISPLAY DISPLAY="$D" SDL_VIDEO_DRIVER=x11 JOB_MEM="${JOB_MEM:-9G}" \
  tools/run/job.sh run "launcher-xvfb" timeout "$secs" "$mkw" --launcher >"$out" 2>&1 &
p=$!
w=""
for _ in $(seq 100); do   # the window by name: xdotool's --pid would look for timeout's
  w=$(DISPLAY=$D xdotool search --onlyvisible --name . 2>/dev/null | tail -1 || true)
  [ -n "$w" ] && break
  kill -0 "$p" 2>/dev/null || break
  sleep 0.1
done
[ -n "$w" ] || echo "no window appeared"
sleep 1
for i in $(seq "$resize"); do
  kill -0 "$p" 2>/dev/null || break
  DISPLAY=$D xdotool windowsize "$w" $((960 + (i * 137) % 1500)) $((540 + (i * 89) % 800)) 2>/dev/null || true
  sleep 0.3
done
for k in $keys; do
  kill -0 "$p" 2>/dev/null || break
  DISPLAY=$D xdotool key --window "$w" "$k" 2>/dev/null || true
  sleep 0.3
done
shots=0
for c in $clicks; do
  kill -0 "$p" 2>/dev/null || break
  if [ "$c" = shot ]; then
    shots=$((shots + 1))
    import -display "$D" -window root "${out%.log}.$shots.png"
  elif [ "$c" != "${c#+}" ]; then
    sleep "${c#+}"
  elif [ "$c" = "${c/,/}" ]; then
    DISPLAY=$D xdotool key --window "$w" "$c" 2>/dev/null || true
    sleep 0.3
  else
    DISPLAY=$D xdotool mousemove --window "$w" "${c%,*}" "${c#*,}" click 1 2>/dev/null || true
    sleep 1
  fi
done
sleep "$wait"
if kill -0 "$p" 2>/dev/null; then
  echo "still running after $resize resizes and $(wc -w <<<"$keys") keys"
  kill "$p"; wait "$p" 2>/dev/null || true
else
  wait "$p" && rc=0 || rc=$?
  echo "ended with code $rc"
fi
echo "font rebuilds: $(grep -c 'fonts at' "$out" || true)"
grep -E "Assertion|FATAL|No window can open" "$out" | head -5 || true
echo "log: $out"
