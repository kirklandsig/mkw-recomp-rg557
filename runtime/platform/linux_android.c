// Android: the entry point SDL's activity calls (SDL_main) and where the game's folder is. The app process is
// app_process64, so the executable's folder says nothing: the app's external files folder stands in for it (mkw.ini,
// the .nup, spirv/, profile/, logs/; adb and a file manager reach it).
#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <android/log.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include "linux_int.h"
#include "platform.h"

int mkw_main(int argc, char **argv);
static char dir[512];

const char *plat_android_dir(void) { return dir; }

// args.txt in the folder: the command line, one argument a line; NAME=VALUE lines set the environment (MKW_* switches).
// Written by the build tools for a test run; a player's folder has none.
static int read_args(char **argv, int cap) {
    static char text[8192];
    char path[600];
    int n = 0;
    snprintf(path, sizeof path, "%s/args.txt", dir);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t len = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[len] = 0;
    for (char *s = strtok(text, "\r\n"); s && n < cap; s = strtok(NULL, "\r\n")) {
        char *eq = strchr(s, '=');
        if (!*s || *s == '#') continue;
        if (eq && *s >= 'A' && *s <= 'Z') *eq = 0, setenv(s, eq + 1, 1);
        else argv[n++] = s;
    }
    return n;
}

int SDL_main(int argc, char **argv) {
    umask(0);   // logs and dumps in the app's external folder are read over adb, by another user
    (void)argc, (void)argv;
    const char *ext = SDL_GetAndroidExternalStoragePath();
    snprintf(dir, sizeof dir, "%s", ext ? ext : "/data/local/tmp/mkw");
    char path[600];
    snprintf(path, sizeof path, "%s/stderr.txt", dir);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0644);
    if (fd >= 0) dup2(fd, 1), dup2(fd, 2), close(fd);
    const char *in = SDL_GetAndroidInternalStoragePath(), *cache = SDL_GetAndroidCachePath();
    if (in) setenv("HOME", in, 1), setenv("XDG_CACHE_HOME", cache ? cache : in, 1);
    if (cache) setenv("TMPDIR", cache, 1);
    setenv("MKW_NO_LAUNCHER", "1", 0);
    setenv("MKW_SPARSE_IMAGES", "0", 0);   // Mali has no sparse residency
    // Memory kept ready is a graphics card's habit: here it is taken from the game, and a race left running was ended by the
    // system after 19 minutes. Without it, and with blocks of 64 MiB (vk_device.c), a race takes ~0.6 GB less at the same speed.
    // Not fewer released textures (MKW_TEX_RELEASED_MIB=256): made again in the busy stretch, 3-6 ms a frame.
    setenv("MKW_VRAM_HEADROOM", "0", 0);
    // The game's own copy of what became a texture is read again only when that texture is made anew. Here it was 1.4 GB more
    // than there is, in compressed swap, which does little for ASTC: every such pool goes to the spill file from the start, as
    // fast as they come (10.15 -> 8.74 GB at the same spot of a race, nothing of the game in swap; RG557, 29/12/2026).
    setenv("MKW_MEM_SPILL_ANY", "1", 0);
    setenv("MKW_MEM_SPILL_FREE_MIB", "0", 0);
    setenv("MKW_MEM_SPILL_MIB_S", "200", 0);
    setenv("MKW_VK_RT_RESERVE", "96", 0);   // of the default 256 MiB, taken at the start and never given back, a race used 83
    // The game moves its render resolution by the GPU time it is told: here it went up a step nearly every frame, fell at
    // the first late one and began again, 380 of 600 frames with new images, and 12 to 91 of those 600 came out white, black
    // or in blocks (Mali-G615, 27/12/2026). With the submit's time it stays at one size: 0 and 1 of 600, at the same speed
    // with MKW_FPS=30 (uncapped, the game takes the time for its pace too: vk_exec_xfer.c MKW_REPORT_GPU_END).
    setenv("MKW_REPORT_GPU_END", "0", 0);
    // Under 14 GB there is one worker, for compilers that take gigabytes a pipeline. Here only the giants do, and those go one
    // at a time (giant_lock): behind one, the first start's draws waited up to 30 s and two gave up.
    setenv("MKW_PIPE_WORKERS", "3", 0);
    setenv("MKW_FENCE_EARLY", "1", 0);     // the recording beside the frame before's GPU work: 50.0 -> 36.6 ms a race frame (26/12/2026)
    struct rlimit nf;
    if (!getrlimit(RLIMIT_NOFILE, &nf)) nf.rlim_cur = nf.rlim_max, setrlimit(RLIMIT_NOFILE, &nf);
    static char name[] = "mkw";
    char *av[64] = {name};
    int n = 1 + read_args(av + 1, 62);
    __android_log_print(ANDROID_LOG_INFO, "mkw", "start in %s, %d arguments", dir, n - 1);
    int r = mkw_main(n, av);
    fflush(NULL);
    _exit(r);   // no orderly end: guest threads may still run
}
#endif
