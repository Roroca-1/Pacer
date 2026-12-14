# Changelog

## 0.3.0 — 2026-12-13

Redesigned the Qt6 interface into a dark OLED telemetry cockpit, reduced background GUI resource usage, and added running version inspection with a secure GitHub Releases auto-updater.

- **Telemetry Deck UI redesign (Qt6 Widgets, zero new dependencies)**:
  - Pitch-black OLED palette (`#090b0e` canvas, `#0d1015` rail, `#11151b` deck cards) with tabular figures (`tnum`) across all live metrics and badges so readouts never jitter horizontally.
  - Deduplicated `LIVE` / `PRESETS` sidebar rail with status indicators and right-aligned FPS pill badges, plus `Ctrl+,` settings navigation.
  - Live-first hero oscilloscope card with giant FPS HUD, cached DPR-aware grid backdrop, translucent emerald gradient trace, and interactive hover-scrub readout; collapses cleanly when editing offline presets.
  - Side-by-side **Frame Cap** and **Pacing Engine** control deck with custom pill toggles, active quick-divisor highlighting, stacked clickable method cards, warm-group Wayland-anchored tooltips, asymmetric hold-to-delete button, and floating Undo toast banner.
  - Streamlined Settings into 4 tabs (merging Background limit into General) and made `install.sh` / `uninstall.sh` runs asynchronous so the UI never freezes.
  - Respects KDE `AnimationDurationFactor` and `PACER_REDUCED_MOTION=1`.
- **Lower GUI resource usage**:
  - Automatic unfocused window throttling: slows `/proc` scans (`2s → 5s`) and caps graph redraws (`≤ 10 Hz`) while visible on another monitor; keeps **0 wakeups/sec** when hidden or minimized.
  - Pre-rendered offscreen `FrameGraph` backdrop cache avoids redrawing grid lines and Y-axis ticks every frame.
- **Version visibility & secure auto-updater**:
  - Always-visible sidebar footer version pill (`v0.3.0`) opening an origin-aware update popover, plus a **Settings → App → Version & Updates** card displaying both the running GUI version and installed layer version (flagging mismatches).
  - Security-hardened GitHub Releases updater: HTTPS + GitHub host allowlist with per-hop redirect verification, download/expansion size caps, optional SHA-256 checksum verification, pre-extraction tar-slip/symlink/special-file rejection, `0700` temporary staging, and atomic binary + layer installation via `install.sh`.
  - Install-mode aware: supports one-click async update + restart for user (`~/.local`) installs and shows copyable package-manager guidance for system (`/usr`) installs. Respects `PACER_NO_UPDATE_CHECK=1` and `PACER_NO_DOWNLOAD=1`.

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
