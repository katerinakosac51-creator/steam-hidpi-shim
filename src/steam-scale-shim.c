// steam-scale-shim.c
//
// LD_PRELOAD shim that forces a Chromium device-pixel-ratio scale on
// every CEF process spawned by Steam's `steamwebhelper`, by hooking
// libcef.so's `cef_initialize` and calling `cef_set_force_device_scale_factor`
// AFTER chaining to the real init (so Chromium's display observer
// infrastructure exists by the time we trigger a scale change).
//
// Project: https://github.com/katerinakosac51-creator/steam-hidpi-shim
// License: MIT
//
// Why this exists
// ---------------
// Steam client manifest 1778281814 (May 2026) closed every previously-
// documented HiDPI scaling path on Linux:
//
//   - The `--force-device-scale-factor=N.N` CLI flag is rejected by
//     steamwebhelper's tightened argv parser (only `--enable*`/`--disable*`
//     pass; everything else aborts with "unrecognized option").
//   - sed-editing `ubuntu12_64/steamwebhelper_sniper_wrap.sh` triggers
//     `BVerifyInstalledFiles` size-mismatch → infinite re-download loop.
//   - `STEAM_ENABLE_WAYLAND=1` is a no-op (zero references in any Steam
//     binary on this build; Steam UI is structurally XWayland-only on
//     Linux without gamescope).
//   - `Settings → Interface → "Scale Text"` is a boolean checkbox
//     (`enable_dpi_scaling`, proto field 5005), not a scale factor.
//   - The numeric scale slider Valve ships exists, but it's bound to
//     `SteamClient.Window.SetGamepadUIManualDisplayScaleFactor` —
//     Big-Picture-/Steam-Deck-only, not the desktop window.
//
// libcef.so's `cef_set_force_device_scale_factor` is the actual mechanism
// CEF uses internally; the JS UI just never calls it. We do.
//
// Why post-init, not pre-init
// ---------------------------
// `cef_set_force_device_scale_factor` ends with a vtable call into
// Chromium's display observer (in disassembly: `mov (%rax),%rcx;
// jmp *0xc8(%rcx)`, libcef offset ~0x29c03fd in manifest 1778281814).
// If you call it BEFORE the real `cef_initialize` runs, the observer
// object's vtable points at uninitialized memory → segfault. Calling
// AFTER the chain is the right window: display infrastructure exists,
// observer notification triggers a UI relayout at the new scale.
// Documented "call before any other CEF call" guidance is misleading
// when the function itself depends on observer init.
//
// Symbol resolution
// -----------------
// steamwebhelper has `DT_NEEDED libcef.so` and `RUNPATH=$ORIGIN`. Both
// `cef_initialize` and `cef_set_force_device_scale_factor` are imported
// as undefined dynamic symbols (138 cef_* symbols total). The cef
// symbols are NOT versioned, so plain LD_PRELOAD substitution wins
// against libcef.so. ld.so emits "wrong ELF class: ELFCLASS64" warnings
// for 32-bit Steam helpers (Steam:i386 bootstrap, sniper-runtime tools)
// — those are harmless: ld.so silently skips the .so for those processes,
// and the 64-bit `steamwebhelper` (which is what calls cef_initialize)
// loads it fine.
//
// Build:
//   gcc -shared -fPIC -O2 -static-libgcc -Wl,--no-undefined \
//       steam-scale-shim.c -ldl -o ~/.local/lib/libsteamscale.so
//
// Use:
//   LD_PRELOAD=$HOME/.local/lib/libsteamscale.so /usr/games/steam
//
// Configurable scale via env var (default 1.6, range 0.1–10.0):
//   STEAM_SCALE_FACTOR=2.0
//
// Verbose hook logging (off by default to keep steady-state log clean):
//   STEAM_SCALE_DEBUG=1

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DEFAULT_SCALE 1.6

static int debug_on(void) {
    const char *e = getenv("STEAM_SCALE_DEBUG");
    return e && *e && *e != '0';
}

#define LOG(...) do { fprintf(stderr, __VA_ARGS__); fflush(stderr); } while (0)
#define DLOG(...) do { if (debug_on()) LOG(__VA_ARGS__); } while (0)

// Confirms the .so loaded into a given process. Logs the process exe
// path so you can tell which child loaded us when debugging.
__attribute__((constructor))
static void shim_loaded(void) {
    char exe[512] = {0};
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n < 0) strncpy(exe, "(readlink failed)", sizeof(exe) - 1);
    DLOG("[steam-scale-shim] LOADED pid=%d exe=%s\n", (int)getpid(), exe);
}

// CEF C-API signatures. cef_capi.h has had these stable across
// recent CEF versions (the underlying global is a `double`, confirmed
// by disassembling the matching getter `cef_get_forced_device_scale_factor`
// which uses MOVSD / 64-bit moves).
typedef void (*cef_set_scale_t)(double);
typedef int  (*cef_exec_t)(const void *args,
                           void *application,
                           void *windows_sandbox_info);
typedef int  (*cef_init_t)(const void *args,
                           const void *settings,
                           void *application,
                           void *windows_sandbox_info);

static double pick_scale(void) {
    const char *e = getenv("STEAM_SCALE_FACTOR");
    if (!e || !*e) return DEFAULT_SCALE;
    char *endp = NULL;
    double v = strtod(e, &endp);
    if (endp == e || v < 0.1 || v > 10.0) {
        LOG("[steam-scale-shim] STEAM_SCALE_FACTOR=%s out of range; "
            "using default %.2f\n", e, DEFAULT_SCALE);
        return DEFAULT_SCALE;
    }
    return v;
}

// Apply once per process. Logs in three phases (entered → resolved →
// applied) so a crash mid-way is localizable from the log.
static void apply_scale_once(const char *site) {
    static int applied = 0;
    if (applied) return;
    applied = 1;
    DLOG("[steam-scale-shim] %s pid=%d: entered apply_scale_once\n",
         site, (int)getpid());
    cef_set_scale_t set_scale =
        (cef_set_scale_t)dlsym(RTLD_NEXT, "cef_set_force_device_scale_factor");
    if (!set_scale) {
        LOG("[steam-scale-shim] WARNING pid=%d: dlsym(cef_set_force_device_scale_factor) "
            "returned NULL — libcef API drifted; continuing without scale override\n",
            (int)getpid());
        return;
    }
    double s = pick_scale();
    DLOG("[steam-scale-shim] pid=%d: calling cef_set_force_device_scale_factor(%.2f) at %p\n",
         (int)getpid(), s, (void*)set_scale);
    set_scale(s);
    DLOG("[steam-scale-shim] pid=%d: cef_set_force_device_scale_factor returned cleanly\n",
         (int)getpid());
}

// cef_execute_process runs in CEF subprocesses (renderer/zygote/utility/
// crashpad). Subprocesses don't have display infrastructure — they read
// the scale via Chromium's child-process command-line propagation.
// We don't call set_scale here (it would crash same as pre-init in browser).
int cef_execute_process(const void *args,
                        void *application,
                        void *windows_sandbox_info) {
    static cef_exec_t real = NULL;
    if (!real) real = (cef_exec_t)dlsym(RTLD_NEXT, "cef_execute_process");
    DLOG("[steam-scale-shim] cef_execute_process HOOK entered pid=%d real=%p\n",
         (int)getpid(), (void*)real);
    return real(args, application, windows_sandbox_info);
}

// cef_initialize runs only in the browser process. Chain real FIRST so
// display observers exist, THEN apply scale so the observer notification
// triggers a layout/scale recalc.
int cef_initialize(const void *args,
                   const void *settings,
                   void *application,
                   void *windows_sandbox_info) {
    static cef_init_t real = NULL;
    if (!real) real = (cef_init_t)dlsym(RTLD_NEXT, "cef_initialize");
    DLOG("[steam-scale-shim] cef_initialize HOOK entered pid=%d real=%p\n",
         (int)getpid(), (void*)real);
    int ret = real(args, settings, application, windows_sandbox_info);
    DLOG("[steam-scale-shim] cef_initialize chained pid=%d returned %d\n",
         (int)getpid(), ret);
    apply_scale_once("post-cef_initialize");
    return ret;
}
