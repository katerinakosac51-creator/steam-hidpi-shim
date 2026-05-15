# steam-hidpi-shim

Tiny `LD_PRELOAD` shim that scales the **Steam desktop UI on HiDPI Linux** by hooking `libcef.so` and calling its existing scale-factor API at the right moment in CEF's lifecycle.

Works around Steam client manifest **1778281814** (May 2026), which closed every previously documented HiDPI fix.

```bash
git clone https://github.com/katerinakosac51-creator/steam-hidpi-shim
cd steam-hidpi-shim
./install.sh
~/.local/bin/steam-scaled   # launches Steam at scale 1.6
```

Override the scale: `STEAM_SCALE_FACTOR=2.0 ~/.local/bin/steam-scaled`.

---

## Why does this exist

If you've Googled "Steam HiDPI Linux" recently you've probably tried — and watched fail — every one of these:

| Approach | Why it doesn't work in client 1778281814+ |
|---|---|
| `steam -forcedesktopscaling 1.6` / `--force-device-scale-factor=1.6` on argv | `steamwebhelper`'s argv parser tightened to allow only `--enable*` / `--disable*` double-dash flags. Everything else now aborts with `unrecognized option '--foo'` before CEF init. |
| `sed`-injecting the flag into `ubuntu12_64/steamwebhelper_sniper_wrap.sh` | Steam's `BVerifyInstalledFiles` checks the wrap script's byte count against the manifest. Any edit changes the size and triggers an infinite re-download loop. |
| `STEAM_ENABLE_WAYLAND=1` env | Zero references in `steam`, `steamwebhelper`, or `gameoverlayrenderer.so` on this build (verified via `strings`). The variable is folklore. The Steam UI binary contains no `wl_*` / `xdg_shell` / `zwp_fractional_scale` strings — Steam's UI is structurally XWayland-only without `gamescope` wrapping it. |
| `Settings → Interface → "Scale Text"` | Boolean checkbox (`enable_dpi_scaling`, proto field 5005, `readBool`/`writeBool`) — toggles whether scaling is *attempted* by the OS layer, not the scale factor. Already on for most setups. |
| The numeric scale slider you've heard exists | Bound to `SteamClient.Window.SetGamepadUIManualDisplayScaleFactor`. The "GamepadUI" prefix means **Big Picture / Steam Deck UI only**, not the desktop window. The slider lives under BPM `Settings → Display → DisplayScaling`. The desktop UI's JS bundle never calls it. |
| `gamescope` wrapping Steam | Works but heavy: separate compositor that wraps games too, separate setup, can affect Wayland/NVIDIA game compatibility. |

Meanwhile `libcef.so` has the function `cef_set_force_device_scale_factor()` exported as a regular C symbol, callable from anywhere that loads libcef. Valve's binary just doesn't call it from the desktop UI's JS code anymore. We do, via LD_PRELOAD.

---

## How it works

`steamwebhelper` dynamically links `libcef.so` (`readelf -d` shows `DT_NEEDED libcef.so`, `RUNPATH=$ORIGIN`). Both `cef_initialize` and `cef_set_force_device_scale_factor` are imported as undefined dynamic symbols (`nm -D | grep ' U cef_'` shows 138 of them). The cef symbols are **not versioned** (`nm -D --with-symbol-versions` confirms no `@VERSION` annotations) — so an LD_PRELOAD'd shim that exports `cef_initialize` wins symbol resolution against libcef.

The shim:

1. Exports its own `cef_initialize`. When `steamwebhelper`'s main calls into it, our version runs.
2. **Chains to the real `cef_initialize` first** via `dlsym(RTLD_NEXT, ...)`.
3. **After the chain returns**, calls `cef_set_force_device_scale_factor(SCALE)`.

CEF's display-observer notification then propagates the scale change through the UI tree.

That's the whole thing. ~150 lines of C, libc-only deps.

---

## Why post-init, not pre-init

The "obvious" implementation calls `cef_set_force_device_scale_factor()` BEFORE chaining to the real `cef_initialize`, on the theory that the global must be set before init reads it. **That crashes.**

Disassembling `cef_set_force_device_scale_factor` in `libcef.so` (manifest 1778281814):

```
0x29c0370 (real impl, tail-called from the exported thunk):
  ...
  call <DisplayManager::Get>     ; returns observer container
  test %rax,%rax
  je   <exit>                    ; null observer = no notify path
  call <DisplayManager::Get>     ; reload
  mov  (%rax),%rcx               ; load vtable from observer object
  jmp  *0xc8(%rcx)               ; vtable call into "scale changed" handler
```

That vtable jump is into Chromium's display-observer infrastructure. If it runs before `cef_initialize` has set up the display manager, `*%rcx` reads from uninitialized memory and the process segfaults.

CEF's docs say *"call before any other CEF call"* but that's misleading — this function depends on observer init that happens *during* `cef_initialize`. The right window is **after** the chain returns; observers exist, the notification path is valid.

Reproduced and confirmed during development. Pre-init log signature:
```
[steam-scale-shim] calling cef_set_force_device_scale_factor(1.60) at 0x...
                                       ← (process dies here, no "returned cleanly" line ever appears)
```
Post-init:
```
[steam-scale-shim] cef_initialize chained pid=N returned 1
[steam-scale-shim] post-cef_initialize: calling cef_set_force_device_scale_factor(1.60) at 0x...
[steam-scale-shim] cef_set_force_device_scale_factor returned cleanly
```

---

## Symbol resolution gotcha (you'll see ld.so warnings — they're harmless)

Steam ships a 32-bit bootstrap (`steam:i386` on Debian/Ubuntu) plus various 32-bit helpers in the sniper runtime. ld.so logs to `~/.steam/steam/logs/console-linux.txt`:

```
ERROR: ld.so: object '~/.local/lib/libsteamscale.so' from LD_PRELOAD cannot be preloaded
       (wrong ELF class: ELFCLASS64): ignored.
```

These are emitted by the 32-bit processes that inherit the env. ld.so silently skips the 64-bit `.so` for them and continues. The 64-bit `steamwebhelper` (the one that actually calls `cef_initialize`) loads it fine. You can ignore the warnings.

If you want them gone, build a matching 32-bit shim and use ld.so's `$LIB` substitution in the LD_PRELOAD path. Most users don't bother.

---

## Configuration

| Env var | Default | Purpose |
|---|---|---|
| `STEAM_SCALE_FACTOR` | `1.6` | Override scale (range 0.1–10.0). |
| `STEAM_SCALE_DEBUG` | unset | Set to `1` to log every hook entry/exit to `webhelper-linux.txt`. |
| `STEAM_BIN` | auto | Override the steam binary path (`/usr/games/steam`, `/usr/bin/steam`, etc.) |
| `STEAM_HIDPI_SHIM_SO` | `~/.local/lib/libsteamscale.so` | Override the shim location (e.g. for system-wide install). |
| `PREFIX` (install only) | `$HOME/.local` | Install root — affects both the launcher and the shim path. |

---

## Maintenance: when CEF API drifts

The shim depends on these libcef symbols continuing to exist:

- `cef_initialize`
- `cef_set_force_device_scale_factor`
- `cef_execute_process` (passthrough only — present in every CEF build)

If a future Steam manifest renames or removes either of the first two, the shim's WARNING line tells you which broke:

```
[steam-scale-shim] WARNING pid=N: dlsym(cef_set_force_device_scale_factor) returned NULL
```

Steam still launches in that case — just unscaled. To repair: re-disassemble libcef to find the new entry point and update the function-pointer typedef in `src/steam-scale-shim.c`. The function signature has been stable across recent CEF versions; the underlying global is `double` (verified by inspecting the matching getter `cef_get_forced_device_scale_factor` which uses `MOVSD` / 64-bit moves).

---

## Subprocesses

Browser process: scaled via post-init `set_scale` call.
Subprocesses (zygote / renderer / utility / crashpad-handler): in practice, the user-visible UI scales correctly end-to-end with this approach. Their `/proc/<pid>/cmdline` does NOT contain `--force-device-scale-factor`, but CEF's display observer notification reaches renderer processes via IPC, which is enough for the ones that fork after our `set_scale` call.

If you ever observe rendered HTML content rendering at native scale while chrome is scaled, the next escalation is to inject `--force-device-scale-factor=N.N` into `cef_main_args_t->argv` from the `cef_initialize` hook so CEF parses it from the command line and propagates it to subprocesses via Chromium's child-process launcher. The current implementation doesn't need this; PR welcome if you do.

---

## Limitations

- **Linux only.** macOS / Windows Steam clients don't use this libcef build.
- **Steam built-in client only.** Doesn't touch Flatpak Steam (different LD_PRELOAD path; should work in principle but untested).
- **Doesn't help in Big Picture mode** — BPM has its own scale slider, use that.
- **Doesn't affect game windows** — only the Steam client UI. Games handle their own DPI.

---

## License

MIT — see [LICENSE](LICENSE).

This is interface code only: it calls Valve-shipped C symbols via standard LD_PRELOAD mechanisms. No Steam binaries are modified or redistributed.

---

## Acknowledgments

Discovered while debugging why a previous wrap.sh-edit scheme stopped working after a Steam self-update. The falsification path through every other "fix" is documented in the table above so the next person doesn't have to repeat it.
