# Android port: Anbernic RG557, Dimensity 8000 series (Mali)

Mario Kart World on an Android handheld: the runtime as `libmain.so` under SDL's activity, the game's own AArch64 code run
as it is, NVN2 over the phone's Vulkan driver. **Not ready to play**: see the known problems. Nothing of the game is here;
everything is built on your machine from your own dump.

Unofficial fan project, not affiliated with or endorsed by Nintendo. Please do not ask for or share the built APK, `libmkwgame.so`,
shader packs or dumps, in issues or anywhere else: they contain the game.

## Where it stands (27/12/2026)

Measured on one device, an Anbernic RG557 (Dimensity 8300, Mali-G615 MC6, driver r44p1, 12 GB, Android 14), game 1.8.0,
a Grand Prix with 24 karts at 540 lines, handheld mode, capped at 30 fps:

| | |
|---|---|
| Each of the 30 courses, the first 45 s | 29.2 fps on average; 20 of them 29.1-30.0, the slowest three 27.1-28.1 (Rafting River, West City, Cave: the game's names). No crash; the worst stutter 572 ms |
| The ten slowest again, each from under 38 °C, 90 s or more | 29.1-29.8 fps, Crown City (`Central`) 28.4. The runs above came one after the other on the charger, at ~48 °C |
| A Grand Prix left running for 19 minutes | 28.2 fps on average, 22-30 by the minute; 115 of 32,807 frames took over 100 ms, the worst 434 ms |
| Render resolution | 960x540, held (see below) |
| Broken frames | None found in 12,271 frames of races on five courses with the version of 28/12/2026, by looking for anything that changes for one frame only. Before it, up to three frames a minute came out with black blocks or without clouds. (This line said "0 of 10,603" until then: that check was too coarse to see them.) |
| Memory | ~12 GB with the swapped part, nearly all the device has |

No other device was tried. The driver must be Vulkan 1.3; no mesh shaders, BC textures or sparse images are needed.

### Known problems

- **The resolution is held**: the game lowers and raises it by the GPU time it is told, and then up to a tenth of the frames came
  out white, black or in blocks (`MKW_REPORT_GPU_END=1`). One cause is fixed (small targets larger than their place in memory);
  the other is not found (45 s of a race on 28/12/2026: 44 bad frames with it, none held). `MKW_FENCE_EARLY`, which lets the
  game write what the GPU still reads, is a suspect.
- **First times**: the very first start takes ~40 seconds to the game (a progress bar), a start after new shaders ~4 minutes once
  many courses were played. The first visit to a course can stand still while it loads (one shader takes 23 s, once) and
  stutters while its lightmaps are converted (kept, up to 4 GB).
- **Heat**: ~48 °C on the outside after a minute of racing on the charger, and Android slows the processor from 43 °C on. Longer
  play costs 1-2 fps in busy areas. The fan's fixed setting (50 %) did not change it.
- **Busy areas**: one thread records the drawing, and there it takes 30-35 ms a frame of the 33 it has (20 elsewhere). Of the
  frames over 100 ms a quarter were loading textures.
- **Memory**: nearly all of it is used. An earlier version was ended by Android after 19 minutes; this one was still running
  then, when the test was stopped.
- Little free memory: a device with 8 GB will most likely not get through a race's load.
- 30 very large compute programs are not built for this GPU (`MKW_GIANT_CS`); no race so far asked for one, and what they
  draw or compute would be missing.
- Things appear at half the console's distance with the settings here (`MKW_DETAIL_DISTANCE=1`; the console's is 2).
- Hardly tested or not at all: sound, saving, Knockout Tour, battles, free roam, more than one player.

## What you need

- A Linux x86-64 PC (WSL2 will do) with 16 GB of RAM or more and ~50 GB free: curl, cmake, ninja, make, a JDK (11+) and
  [uv](https://docs.astral.sh/uv/).
- Android NDK **r28c**, and the SDK's `platforms;android-35` and `build-tools;35.0.0`.
- Your own dump of version **1.8.0**, already decrypted, as a `.nup` (what the project's setup reads; no keys, no decryption here).
- An arm64 device with Android 13 or newer, 12 GB of memory, ~30 GB free and USB debugging on. No root.

## Building

```sh
export ANDROID_NDK=~/android-ndk-r28c ANDROID_SDK_ROOT=~/Android/Sdk
android/scripts/deps.sh                 # libraries and the shader compiler: minutes, once
android/scripts/prepare.sh GAME.nup     # C and shaders from your copy: 7 minutes on a desktop PC, once
android/scripts/build.sh                # 12 minutes on the same PC the first time; 'build.sh runtime' after a change: a minute
android/scripts/package.sh              # build/android/mkw.apk: holds the game's code, never share it
android/scripts/install.sh GAME.nup     # the .nup only the first time
```

All five were run in this order from a fresh clone, except that the game's `.nup` was on the device already. If one stops, please
report it with its last lines.

All of it lands in `build/android` (`MKW_WORK` for another place), which git ignores.

## Files

- [scripts/](scripts/README.md): the build, from the libraries to the device.
- [app/](app/README.md): the activity, the manifest and the settings measured.

## How it differs from the desktop builds

- The game's own code runs natively, patched at start where the host must step in (`runtime/cpu/guest_native.c`): half the
  cycles of the C.
- Game memory is dma-buf memory the driver imports, so the GPU reads it without copies (`runtime/gfx/vk/mem/vk_mem_zc.c`).
- Mali's shader compiler needs up to 3 GB for some programs: its own memory pool, one of them at a time
  (`runtime/gfx/vk/device/mali_arena.c`). The largest one a race needs, the ambient light of characters and items, took 7 GB for
  8 seconds at the first start; it is kept afterwards.
- BC textures are decoded on the CPU, BC6H encoded again as ASTC HDR and kept (`vk_bcdec.c`, `vk_astc_hdr.c`).
- Mesh draws run as compute, together ahead of their pass (`MKW_MESH_AHEAD`), so a tile-based GPU does not store and load its
  targets for each.
- Spin waits pause with ISB: YIELD does nothing on these cores.
- Each frame names the refresh it is shown at (`MKW_DISPLAY_TIME`, VK_GOOGLE_display_timing).

A runtime tuned with a profile took ~16 % less CPU on the drawing threads: `build.py --rt-pgo gen=DIR` writes one,
`RT_PGO=FILE.profdata android/scripts/build.sh runtime` uses it.

## Reporting

Say the device, its chip and Android version, the course, and attach `stderr.txt` from
`Android/data/org.mkwrecomp.app/files`. Look through it first: it names folders of your device.
Please report here, not to mkw-recomp: these are this branch's bugs.
