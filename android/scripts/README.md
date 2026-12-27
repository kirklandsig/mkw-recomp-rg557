# android/scripts

The Android build, in the order they run ([android/README.md](../README.md) says how).

| File | What |
|---|---|
| `env.sh` | Paths and tools, sourced by the others (`MKW_WORK`, `ANDROID_NDK`, `ANDROID_SDK_ROOT`) |
| `deps.sh` | zstd, Opus, libvpx, SDL3 and headers for Android; Python packages |
| `glslc_kit.py` | glslc, spirv-opt and spirv-val for the PC, from the packages `tools/build/dist.py` pins |
| `prepare.sh` | From your copy of the game: program files, C, shaders as SPIR-V |
| `lane16.py` | The four compute programs that index by the console's lane number, for GPUs with 16 lanes a subgroup |
| `build.sh` | `libmain.so` (the runtime) and `libmkwgame.so` (the game's code) |
| `embed.py` | The fonts and the changelog as lists of bytes, for the NDK's compiler, which has no `#embed`; `build.sh` calls it |
| `gen_native_patches.py` | `guest_native_patches.h`, the code patches as a table for `runtime/cpu/guest_native.c` |
| `game_lib.py` | Links `libmkwgame.so` |
| `package.sh` | The APK, without Gradle |
| `install.sh` | The APK, the game's files and the settings onto the device |
