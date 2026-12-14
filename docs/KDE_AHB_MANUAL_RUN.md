# Manual KDE Plasma bring-up on the A32 ZenFox AHB stack

Verified on the Samsung **SM-M326B** (`RZCT20M4W8A`, Mali-G57 MC3,
Android 13, Termux native + Anland Termux).

Run every command in the **Termux app** as the normal Termux user. This is not
a PRoot session and not an adb shell.

## What must already exist

| Path | Purpose |
| --- | --- |
| `~/startplasma-anland-drm.sh` | Anland's Plasma launcher; starts the daemon, DBus and `startplasma-wayland` |
| `~/mali-wsi-native/build/` | ZenFox `libEGL`, `libGLES`, `libGL`, `libgbm`, `libdrm`, `libvulkan` |
| `~/mali-wsi-native/kwin-libs/` | Symlinks to the build; first entry in `LD_LIBRARY_PATH` |
| Anland Termux APK | Android-side display consumer |
| `kwin-anland`, `plasma-desktop`, `xwayland` | Termux packages |

The fake ZenFox `libdrm` is essential. It makes KWin's
`open("/dev/dri/renderD128")` succeed without a real DRM device. If it is not
preloaded KWin logs:

```text
Failed to open drm node /dev/dri/renderD128: No such file or directory
kwin_backend_anland: no usable DRM render device; cannot bring up OpenGL compositing
```

and the Anland surface stays black.

## One-command launcher

The checked-in wrapper does the cleanup and environment setup:

```sh
nohup bash ~/startplasma-anland-ahb.sh > /sdcard/Download/plasma-ahb.log 2>&1 &
```

Wait a few seconds, then open the **Anland Termux** app. The desktop should
appear after the wallpaper.

## Manual commands

Open a fresh Termux session and run:

```sh
# 1. Runtime and library paths
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-$TMPDIR/run}"
mkdir -p "$XDG_RUNTIME_DIR"
chmod 700 "$XDG_RUNTIME_DIR"

export LD_LIBRARY_PATH="$HOME/mali-wsi-native/kwin-libs"
export LD_PRELOAD="$HOME/mali-wsi-native/kwin-libs/libdrm.so.2"

# 2. Renderer selection
export KWIN_COMPOSE=O2ES
export QT_OPENGL=es
export QT_QUICK_BACKEND=opengl
export QSG_RHI_BACKEND=opengl
export EGL_DEBUG=1

# 3. Remove stale compositors and Wayland sockets
pkill -9 -f kwin_wayland 2>/dev/null || true
pkill -9 -f plasmashell 2>/dev/null || true
pkill -9 -f startplasma 2>/dev/null || true
rm -f "$XDG_RUNTIME_DIR"/wayland-0*

# 4. Start Plasma with a readable log
nohup bash "$HOME/startplasma-anland-drm.sh" \
    > /sdcard/Download/plasma-ahb.log 2>&1 &
```

Then switch to the **Anland Termux** app.

## Verify the AHB path

```sh
grep -E "ZERO-COPY PATH ACTIVE|Failed to open drm|no usable DRM|consumer disconnected" \
    /sdcard/Download/plasma-ahb.log | tail -20
```

A working session contains:

```text
[shim] dmabuf: AHB format 5 (native BGRA)
[shim] EGLImage via native_buffer (AHardwareBuffer_to_ANativeWindowBuffer)
[shim] blit: depth=32 fmt=5 alpha=copy
[shim] dmabuf: ZERO-COPY PATH ACTIVE (720x1600, 4 buffers)
[shim] sync: EGL fence (full) | buffers: 4
```

`ZERO-COPY PATH ACTIVE` only means the producer/consumer buffer ring is up.
Confirm visually that the panel, wallpaper and a window are present.

## Stop or restart

To stop:

```sh
pkill -9 -f kwin_wayland 2>/dev/null || true
pkill -9 -f plasmashell 2>/dev/null || true
pkill -9 -f startplasma 2>/dev/null || true
```

To restart, run the manual block again. Do not start a second KWin while the
first is alive.

## Troubleshooting

| Symptom | Check | Fix |
| --- | --- | --- |
| Black Anland surface, `Failed to open drm node` | `grep -E "Failed to open drm|no usable DRM" /sdcard/Download/plasma-ahb.log` | `LD_PRELOAD` is missing or points to the wrong `libdrm.so.2` |
| `unable to lock lockfile ... another compositor is running` | old `kwin_wayland`/`kwin_wayland_wrapper` still alive | run the cleanup block, remove `$XDG_RUNTIME_DIR/wayland-0*`, start once |
| `ZERO-COPY PATH ACTIVE` but screen black | Anland consumer disconnected during startup | switch back to Anland; if still black, cleanup and start once more |
| `Could not connect to display :2` after a crash | Xwayland died with KWin | cleanup block; start KWin again |
| Panel/wallpaper missing but cursor draws | `plasmashell` not running | check `ps -A -o pid,comm | grep plasmashell`; start once, do not run two compositors |
| Software rendering / llvmpipe | `LD_LIBRARY_PATH` order | `~/mali-wsi-native/kwin-libs` must be first |

## Rebuild the native WSI libraries

```sh
cd ~/mali-wsi-native
make egl gl gles gles1 gbm drm vulkan cl -j"$(nproc)"
```

`kwin-libs` holds symlinks into `../build`, so a rebuild is picked up by the
next Plasma start. Running processes keep the old libraries; restart Plasma.

## Notes

- `LD_PRELOAD` carries only the fake `libdrm`. Do not preload `libGL` or
  `libEGL`; they must be resolved through `LD_LIBRARY_PATH`.
- Keep `~/mali-wsi-native/kwin-libs` first in `LD_LIBRARY_PATH` for the whole
  session so apps launched from Konsole inherit it.
- `startplasma-anland-drm.sh` reuses the Anland daemon when it is already
  running. If the Anland app was force-stopped and the daemon restarted, restart
  KWin/Plasma so it reconnects to the current daemon.
- A successful AHB bind is not a performance result. Producer FPS, Present
  completion, Android redraw and visible scanout are separate measurements.
