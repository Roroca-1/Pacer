# Changelog

## 0.2.0 — 2026-11-20

Complete native rewrite for lower resource usage, smaller disk footprint, tighter frame pacing, and lower latency.

- **Pure C11 hook layers (`libc`-only)**: rewrote `libVkLayer_pacer.so` and `libpacer_gl.so` in C11 with zero
  `libstdc++`, `libm`, `libgcc_s`, or `libatomic` dependencies, shrinking total library size from ~6.2 MB to
  ~174 KB across 64-bit and 32-bit builds.
- **Native C++17 Qt6 Widgets GUI & pure C11 `pacer-ctl` CLI**: replaced the Python/PySide6 GUI (~300–500 MB
  runtime dependency footprint) and Python CLI with compiled native binaries (~492 KB GUI + ~19 KB CLI).
  Event-driven `QFileSystemWatcher` and dynamic timer gating deliver 0 wakeups/sec when minimized or in the tray.
- **Improved frame pacing & reduced judder**:
  - 2-stage `clock_nanosleep` with a 32-sample proactive overshoot-tracking hybrid waiter and tiered `pause` spin.
  - Bounded phase-debt slewing to recover cleanly from hitches without long–short frame zigzags.
  - Spinless `Balanced` mode with a robust p94 quantile CPU-time estimator for near-Smooth pacing with low latency
    and low CPU usage.
  - Lower presentation overhead: lock-free Vulkan swapchain lookup, zero-alloc cached OSD drawn before the wait,
    and early `glFlush()` before waiting in OpenGL.
  - 0-wakeup in-game background thread (`poll()` on `inotify` + single `libxcb`/XInput2 connection).
- **GUI improvements**:
  - Draggable, persisted sidebar splitter (`gui_sidebar_width`) with smooth resize and clean hover/drag styling.
  - Expanded refresh-rate quick presets to cover all integer divisors ≥ 30 Hz inside a wrapping flow layout.
  - Fixed Qt 6.12 stylesheet spinbox editing width and KDE Plasma platform-theme font clipping.

## 0.1.0 — 2026-11-11

First public release.

- Implicit Vulkan layer (native Vulkan, DXVK, VKD3D-Proton, Proton; 32- and 64-bit) and OpenGL preload hook (`pacer-run`).
- Three limiting methods: Smooth (absolute-grid frame pacing with constant frame-start phase), Low latency
  (wait after present), Balanced (predictive wake-up).
- Per-game presets applied automatically on launch; live reload of presets and settings.
- In-game hotkeys (X11/XWayland) that cycle refresh-rate divisors, a custom list, or a fixed step; `pacer-ctl` for
  desktop shortcuts on native Wayland; Vulkan OSD.
- Refresh-aware quick presets, locked to the exact display refresh rate.
- Live frametime graph, 1% lows, long-run frametime σ, deviation from target and frame-start σ.
- Background (unfocused) limit, Vulkan present-mode override, limits up to 20000 FPS.
- Game titles from Steam, Faugus, Lutris, Heroic and a downloaded public executable list (not bundled).
- Migrates presets from the pre-release name `fpslimiter` and removes its old install.
