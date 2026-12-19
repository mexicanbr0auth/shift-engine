<p align="center">
  <img src=".github/shift-engine-banner.png" alt="Shift Engine" width="100%" />
</p>

<p align="center">
  <a href="https://arcanite24.github.io/shift-engine/play/">
    <img src=".github/play-webgpu-button.svg" alt="Play in Browser (WebGPU) — Drop your .iso and drive" width="500" />
  </a>
</p>

# Shift Engine

A native C++20 clean-room engine (Vulkan 1.3, Metal 3, DirectX 12, and WebGPU) for playing your own copy of *Forza Horizon* (2012, Xbox 360) on Windows, Linux, the Steam Deck, Apple Silicon Macs, Android, and right in a WebGPU browser.

[Play in Browser (WebGPU)](https://arcanite24.github.io/shift-engine/play/) · [Download](https://github.com/arcanite24/shift-engine/releases/latest) · [Documentation](https://arcanite24.github.io/shift-engine/) · [Install guide](docs/player/INSTALL.md) · [Modding](docs/player/MODS.md) · [Benchmarks](docs/BENCHMARK.md)

## Fork focus: Native Android ARM Mali

This development fork of [arcanite24/shift-engine](https://github.com/arcanite24/shift-engine) focuses on Android ARM64 compatibility and performance with the device's **original system Vulkan driver** on ARM Mali GPUs. Development happens on `feature/mali-native-compat`; upstream history, credits, clean-room rules, and GPL-3.0-or-later licensing are preserved.

For Mali, rendering uses Android's system Vulkan loader and proprietary ARM driver. The Mali path does not use PanVK, Turnip, Mesa as its rendering backend, or ANGLE. Other platforms and GPU backends remain part of the upstream engine. The fork does not include game files or alter the user's game assets.

### Implemented in this fork

- **Mali driver selection and reporting:** the Android launcher offers **System Vulkan — Mali Optimized**. Runtime detection uses Vulkan device and driver properties and actual feature/format support; Mali-specific diagnostics are local and use the `MaliCompat` log tag.
- **Texture compatibility:** BC1–BC5 textures can fall back to the existing CPU decoders when the driver rejects the compressed image format. The fallback preserves mip levels, alpha/data channels, sRGB choice, and image-view swizzles. The multi-title upload path also decodes unsupported BC textures instead of substituting a gray placeholder.
- **Vulkan upload correctness and cache:** image upload barriers and transfer-to-graphics queue synchronization were corrected. FH1 texture conversions use a bounded, persistent cache with validation and atomic replacement; the launcher can clear that cache.
- **Graphics and diagnostics:** the launcher includes a Mali Balanced preset and Mali diagnostic/cache controls. A dynamic-resolution fallback now enables GPU timestamps when viewport DRS cannot be used with the active effects, and reacts faster to sustained overload. This changes render resolution adaptively; it does not remove game textures or materials.
- **Android menu:** Floating Bento Glass (white/black) — floating top pill navigation in landscape, bento Play dashboard, large-radius glass cards and monochrome controls across Play, Setup, Content, Saves, Wi-Fi Sync and Settings.
- **Touch HUD:** Android defaults to **Ultra Minimal** — large ghost steering/pedal targets, pause plus a `...` utility tray, and a compact status-dot FPS pill. Neon/Classic/Performance/Custom presets, size, opacity, and FPS visibility remain configurable. The draggable per-control layout editor is not implemented yet.
- **Android CI:** [GitHub Actions](https://github.com/mexicanbr0auth/shift-engine/actions/workflows/android-arm64.yml) runs synthetic tests and builds, signs, and publishes ARM64 APK artifacts on successful builds.

### Validation status

- On the Samsung SM-A075M / Mali-G57 MC2, the Vulkan probe confirmed the proprietary driver and tested usable fallback formats. BC1–BC7 are unavailable natively; BC1–BC5 synthetic decoder vectors and shader validation passed. See [MALI_TEST_RESULTS.md](MALI_TEST_RESULTS.md) for details and limitations.
- The Android ARM64 build and synthetic test workflow passed for commit `9f5f5806`.
- The user confirmed that the game runs and the previously missing textures are now visible. Latest device feedback after the adaptive-resolution change reports about **35 FPS on Medium** and **25–30 FPS on Mali Balanced**. This is a user-reported smoke test, not a controlled benchmark, and does not demonstrate a performance improvement yet.
- A controlled before/after run on the phone is still needed for GPU/CPU frame time, DRS scale, 1% lows, thermal behavior, and visual comparison. BC6H/BC7 handling, NEON decoder optimization, and ASTC/ETC2 transcoding are not claimed as implemented.

See [MALI_COMPATIBILITY.md](MALI_COMPATIBILITY.md), [MALI_WORKAROUNDS.md](MALI_WORKAROUNDS.md), and [MALI_TEST_RESULTS.md](MALI_TEST_RESULTS.md) for the implementation notes, diagnostics, and test record.

## Android multiplayer prototype

A separate experimental protocol for direct private-network free roam is being developed for two Android phones connected to the same ZeroTier network. It now includes a versioned/checksummed vehicle-state codec, non-blocking one-peer UDP host/join transport, and a fixed-capacity interpolation buffer for remote vehicle motion. It does **not** yet provide an in-game host/join flow or playable network sessions. See [ANDROID_MULTIPLAYER.md](docs/ANDROID_MULTIPLAYER.md) for status and the next integration steps.

## Bring your own disc

This repository and its release packages contain **only independently written engine source code, tools, and compiled shaders**. They do **not** contain the game, extracted assets, executable modules, generated translations, or any copyrighted game data.

- **You supply your own game files.** Point the launcher or setup script at your *Forza Horizon* retail `.iso` image or extracted disc folder (`media/` and `default.xex`), and optionally your own Title Update v4 and DLC STFS packages.
- **Nothing is downloaded or uploaded.** Setup indexes your files locally into your user data folder, streams vehicles directly from disc without modifying your disc folder or the repository, and imports existing saves strictly read-only.
- **Independent implementation.** All engine code and shaders here are independently authored — never copied from disassembly, decompiled output, or generated recompilation code, and never bundling retail game data or keys. Engine sources are checked by `tools/check-provenance.py`, and release packages are verified against your game tree with `tools/check-binary-content.py`.

Not affiliated with or endorsed by Microsoft, Xbox, Turn 10 Studios, or Playground Games.

## Screenshots

Captured in **Shift Engine v0.3.0** (`ultra` preset, native 1080p) running against a retail *Forza Horizon* disc:

<p align="center">
  <img src="site/static/screenshots/colorado-sunset-race.jpg" alt="8-car Red Rock sunset race in Shift Engine v0.3.0" width="100%" />
</p>

| | |
| :---: | :---: |
| ![Midday Colorado mountain highway race in a Ferrari 458 Spider](site/static/screenshots/colorado-highway-race.jpg)<br/><sub>Midday Colorado mountain highway race (4-tier PVS/LOD &amp; cascaded sun shadows)</sub> | ![Cockpit view inside a Ferrari 458 Spider with backlit gauges and 3-band mirrors](site/static/screenshots/cockpit-view.jpg)<br/><sub>Cockpit view with live instrument cluster, animated hands, and 3-band mirrors</sub> |
| ![Golden-hour Rockies vista with snow-capped peaks and SRT Viper GTS](site/static/screenshots/colorado-rockies-sunset.jpg)<br/><sub>Golden-hour Rockies open world (calibrated 24-hour sky, water, and terrain blending)</sub> | ![Night driving on a Colorado mountain road in a Nissan Skyline GT-R](site/static/screenshots/colorado-night-drive.jpg)<br/><sub>Night driving with volumetric headlights, starfield sky, and roadside spectators</sub> |

## Highlights (v0.3.0)

- **Multi-API native renderer:** Vulkan 1.3, Metal 3 (via bundled MoltenVK + Apple MetalFX), DirectX 12, and WebGPU (42 native WGSL shaders) with split-bindless GPU-driven world culling, Hi-Z occlusion, 4-tier World PVS/LOD, retail sky/time-of-day/terrain/water/grass shaders, live MSAA (`Off`/`2x`/`4x`), XeGTAO, Hi-Z SSR, per-monitor HDR10, and configurable **Shadow Draw Distance** (extending cascaded & tree shadows up to `Ultra` / `Extended`).
- **120 Hz physics, damage & AI tuning:** Per-car disc database physics, surface friction, 3D driving line, rewind buffer, soft-body **vehicle damage & panel deformation** with cracked glass, multi-car race AI and road traffic, and live **AI Rubberbanding** controls (on/off, strength, catchup, and slowdown curves).
- **Authentic Anark UI4 & 4K vector typography:** Parses the disc's `.bgf`/`.bsg`/`.fbf` scenes (`SUPER_STACKER` & 9-slice layouts), `.xds` masks, and all 11 vector fonts with 4K rasterization buckets (up to 192 px), live settings (<kbd>F6</kbd>), achievements (<kbd>F7</kbd>), Photo Mode (<kbd>P</kbd>), replays, and 12-phase frame profiler (<kbd>F3</kbd>).
- **Real-time spatial audio & radio:** Allocation-free RT audio thread with in-process XMA2 decoding, retail-matched low-mid engine punch DSP, FEV1 envelopes, 12-slot overrun/backfire pools, 3D world acoustics, all 3 disc radio stations (`dr_mp3`), and a built-in Custom Radio Station Builder.
- **Zero-bake setup & cross-platform saves:** Drop your `.iso` image or extracted disc folder into `shift-launcher`, Android's on-device setup, or the `/play/` WebGPU browser app — cars stream directly from disc without a multi-gigabyte car bake. Supports Title Update v4, DLC, Horizon Rally, 1000 Club, `mods.toml` overlays, multi-profile career saves, read-only PinyonShift/Xenia import, and LAN Wi-Fi Sync.

## Benchmarks (v0.3.0 uncapped vs. PinyonShift)

Measured uncapped on the same machines (`carview --bench`, full FX + audio + HUD enabled) against PinyonShift's published numbers on identical hardware. See the [Performance page](https://arcanite24.github.io/shift-engine/performance/) for full per-device breakdowns and methodology.

| Device | Workload & resolution | Shift Engine v0.3.0 | PinyonShift | Speedup |
| --- | --- | ---: | ---: | ---: |
| Desktop (`multivac` — Ryzen 7 5800X, RTX 4080) | 8-car race, 720p (`1x`) no MSAA | **836.8 fps** (`1.16 ms`) | 119 fps (`8.41 ms`) | **7.0×** |
| Desktop (`multivac` — Ryzen 7 5800X, RTX 4080) | 8-car race, 1440p (`2x`) 4× MSAA | **574.0 fps** (`1.63 ms`) | 118 fps (`8.5 ms`) | **4.9×** |
| Desktop (`multivac` — Ryzen 7 5800X, RTX 4080) | 8-car race, 4K (`3x`) 4× MSAA | **437.6 fps** (`2.27 ms`) | 102 fps (no MSAA) | **4.3×** |
| macOS (`minivac` — Apple M4 Pro, MoltenVK) | Free roam, 720p (`1x`) 4× MSAA | **396.5 fps** (`2.53 ms`) | 120 fps (display cap) | **3.3×+** |
| macOS (`minivac` — Apple M4 Pro, MoltenVK) | Free roam, 1440p (`2x`) no MSAA / 4× MSAA | **261.6 / 211.2 fps** | ~82 / ~51 fps | **3.2–4.1×** |
| macOS (`minivac` — Apple M4 Pro, MoltenVK) | 8-car race, 4K (`3x`) 4× MSAA | **128.4 fps** (`7.20 ms`) | — | — |
| Android (`Odin 2 Portal` — Snapdragon 8 Gen 2, Adreno 740) | Free roam / 8-car race, 720p `smooth-60` (2× MSAA) | **134.1 / 103.6 fps** | ~60 fps (`SMOOTH 60`) | **1.7–2.2×** |
| Android (`Odin 2 Portal` — Snapdragon 8 Gen 2, Adreno 740) | 8-car race, 720p `retail` (4× MSAA) | **73.0 fps** (`13.47 ms`) | ~52 fps (4× MSAA) | **1.4×** |
| Laptop (`blindvac` — Core i5-8250U, Intel UHD 620) | 8-car race, 720p `low-power` / `low` | **79.5 / 42.8 fps** | 19.7 / 12.5 fps | **3.4–4.0×** |

## Supported platforms

| Platform | Graphics API | Packaging | Notes |
| --- | --- | --- | --- |
| Web Browser (Desktop) | WebGPU (WASM + pthreads) | Standalone at [arcanite24.github.io/shift-engine/play](https://arcanite24.github.io/shift-engine/play/) | Zero install — drop your `.iso` locally into OPFS in Chrome/Edge; keyboard & gamepad (with rumble) supported |
| Windows 10 / 11 (x64) | Vulkan 1.3 / DirectX 12 | Portable `.zip` with `shift-launcher.exe` | Tested on NVIDIA RTX, AMD Radeon, and Intel integrated GPUs |
| Linux / Steam Deck (x86-64) | Vulkan 1.3 (RADV / NVIDIA) | `.zip` with `shift-launcher` + Steam shortcut | Requires glibc 2.38+ (SteamOS 3.7+, Ubuntu 24.04+) |
| macOS 13.3+ (Apple Silicon) | Metal 3 / Vulkan via MoltenVK | `Shift Engine.app` bundling `libMoltenVK.dylib` | Unsigned bundle; approve once in System Settings |
| Android 10+ (arm64, API 29+) | Vulkan 1.1+ (system or Mesa Turnip) | `shift-drive-arm64.apk` (launcher-first + Wi-Fi Sync) | On-device ISO/STFS/mod setup, save manager, touch HUD, and full gamepad support |

## Quick start (players)

### Option A: Play in your browser (WebGPU, no install)

1. Open **[Play in Browser](https://arcanite24.github.io/shift-engine/play/)** in a WebGPU-capable browser (Chrome 113+ or Edge 113+).
2. Drop your own *Forza Horizon* `.iso` onto the page — everything stays 100% local in your browser's Origin Private File System (OPFS), with nothing uploaded.
3. Click **Play** and drive with keyboard or Xbox/PlayStation/standard gamepads.

### Option B: Native desktop & Android

1. Download the release archive for your platform from [GitHub Releases](https://github.com/arcanite24/shift-engine/releases/latest) and verify its checksum against `SHA256SUMS.txt`.
2. Unpack the archive and launch **`shift-launcher`** (`shift-launcher.exe` on Windows, `./shift-launcher` on Linux, or `Shift Engine.app` on macOS).
3. On the **Setup** tab, drop or browse your `.iso` image or extracted disc folder (containing `media/`) and click **Run Setup**. Setup verifies your disc and builds the compact Colorado world index — vehicles stream directly from disc with no multi-gigabyte car bake required.
4. *(Optional)* Use the **Saves** tab to manage career profiles or import an existing save read-only from **PinyonShift** / Horizon 1 exports, **Content** to drag-and-drop Title Update v4 / Rally / 1000 Club / DLC STFS packages, **Mods** / **Radio** / **Controls** to customize your install, or **Android** to sync files over local Wi-Fi.
5. Configure your graphics preset, resolution, window mode, backend, VSync, and FPS cap on the **Play** tab (kept bidirectionally in sync with in-game `settings.txt`) and click **Play**.

Prefer the command line? Run setup directly:

```powershell
# Windows (PowerShell)
.\setup.ps1 D:\fh1\disc
```

```sh
# Linux / macOS
./setup.sh ~/fh1/disc
```

See [docs/player/INSTALL.md](docs/player/INSTALL.md) and the [Install documentation](https://arcanite24.github.io/shift-engine/install/) for Portable Mode, Steam Deck Gaming Mode, macOS shortcuts, Android on-device setup & Wi-Fi Sync, and wheel/controller configuration.

## Building from source

### Prerequisites

- **CMake 3.25+** and **Ninja**
- **C++20 compiler:** MSVC 2022 (Windows), GCC 13+ or Clang 17+ (Linux), Apple Clang / Xcode Command Line Tools (macOS), or Android NDK r27+ (Android)
- **Git** (CMake `FetchContent` pulls pinned dependencies listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md))
- **No Vulkan SDK required:** Vulkan headers, `volk`, and `VulkanMemoryAllocator` are fetched automatically, and prebuilt SPIR-V shaders live in `apps/carview/shaders/prebuilt/`. If `glslangValidator` or `glslc` is installed, shaders are compiled from source automatically.

### Windows

```powershell
.\tools\build-windows.ps1
ctest --test-dir build -LE corpus --output-on-failure
```

### Linux

Install X11/Wayland, audio, and development headers for SDL3 (on Ubuntu/Debian: `cmake ninja-build build-essential pkg-config libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxfixes-dev libxss-dev libwayland-dev libxkbcommon-dev libasound2-dev libpulse-dev libdbus-1-dev libudev-dev`), then:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build -LE corpus --output-on-failure
```

### macOS (Apple Silicon)

```sh
brew install cmake ninja molten-vk
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build -LE corpus --output-on-failure
```

### Android (arm64 APK)

Requires Android SDK (API 35 platform and build-tools), Android NDK r27+, and JDK 11+:

```sh
cmake -S . -B build-android -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
  -DSHIFT_BUILD_LAUNCHER=OFF
cmake --build build-android --target carview
python3 tools/android-apk.py --build build-android
```

`android-apk.py` automatically bundles the open-source Mesa Freedreno Turnip driver in `assets/drivers/turnip/` (loaded rootlessly on Qualcomm Adreno GPUs via `libadrenotools` with `TU_DEBUG=sysmem` and Adreno GPU Turbo, with automatic fallback to the system Vulkan driver on non-Adreno GPUs or when **System** is selected in the launcher). Built-in Android graphics presets cover all three mobile targets: **Low Power** (540p + VRS, 512px textures, lowest RAM/VRAM), **Performance 120** (720p CAS + VRS, 120 Hz display lock + ADPF), **Smooth 60** (720p CAS + 2x MSAA + VRS, 60 Hz), **Quality 30** (native 1080p, 2x MSAA, shadows, GTAO, volumetric fog), and **Best Graphics** (`ultra`, native 1080p OLED showcase with SSR, high shadows/PCSS, GTAO, contact shadows, hex-tiling, and car clearcoat detail).

### Web (WebGPU / Emscripten)

Requires [Emscripten SDK](https://emscripten.org/) (with `emdawnwebgpu` / `WebGPU` support) and Python 3:

```sh
emcmake cmake -S . -B out/web-wasm -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/web-wasm --target carview
python3 site/build.py --offline --out site/_build --web-dist out/web-wasm/apps/carview
python3 tools/serve-web.py --dir site/_build --port 8090
```

Then open `http://127.0.0.1:8090/play/` in Chrome or Edge.

See the [Building guide](https://arcanite24.github.io/shift-engine/building/) for shader regeneration, corpus tests, and packaging (`tools/package.py`).

## Developer documentation

Deep-dive technical references for engine developers, contributors, and modders live on the docs site:

- [Architecture & headless C++20 libraries](https://arcanite24.github.io/shift-engine/architecture/) — 6-tier acyclic CMake DAG, embedding `libs/`, threading model, and frame lifecycle
- [Vehicle physics, tyres, damage & AI](https://arcanite24.github.io/shift-engine/physics/) — 360 Hz substep loop, two-load combined-slip tyres, coupled 4×4 LSD/AWD solver, BVH8 AVX2/NEON collision, 10×10×10 voxel damage grid, AI planner/rubberbanding, FFB, and Forza UDP telemetry
- [Renderer, RHI & shaders](https://arcanite24.github.io/shift-engine/rendering/) — Vulkan 1.3 / DirectX 12 / Metal 3 / WebGPU RHI, 10-stage HDR pipeline, `WorldGpu`, CSM shadows, and GLSL/SPIR-V/WGSL toolchain
- [Asset formats & disc streaming](https://arcanite24.github.io/shift-engine/formats/) — zero-bake `.iso`/STFS streaming, `gamedb.slt`, `.xds` detiling, `.carbin`, and `HEXY`/`.pvsz` world visibility
- [Real-time audio & UI4](https://arcanite24.github.io/shift-engine/audio-and-ui/) — lock-free SPSC RT audio thread, XMA2/engine DSP/FEV1/acoustics, Anark UI4 scenes, and 4K VFont atlas
- [Performance & benchmarks](https://arcanite24.github.io/shift-engine/performance/) — 4-device uncapped v0.3.0 benchmarks vs. PinyonShift and `tools/benchmark.py`

## Repository layout

| Path | Contents |
| --- | --- |
| `libs/fh1data` | Format readers: FH1 ZIP/LZX archives, `.xds` textures, `.carbin` models, Colorado geometry/PVS/materials, `.bgf`/`.bsg`/`.fbf` UI scenes, vector fonts |
| `libs/data` | Game database rules and event restriction decoding (`gamedb.slt`, opened read-only) |
| `libs/cars` | Install resolver (disc, Title Update v4, DLC), merged car catalog, direct-from-disc & `.shiftbake` loader, mod overlay |
| `libs/drive` | Car physics, suspension/tyres, driving assists, rewind buffer, driving line, AI drivers, cameras, rumble/wheel/DualSense input |
| `libs/world` | Colorado world streaming, collision, time-of-day sky, smashables, world animations |
| `libs/audio` | Engine sound synthesis, FSB4/XMA2 parsing, radio scheduler (`dr_mp3`), voiceover, acoustics |
| `libs/traffic`, `libs/freeroam`, `libs/race` | Road network and traffic, collectibles/barn finds/outposts/PR stunts, race modes, Rally, and 1000 Club |
| `libs/garage`, `libs/profile` | Garage, upgrades/tuning/PI, livery/paint, multi-profile career saves, backups, read-only PinyonShift/Xenia import, LAN save sync |
| `libs/rhi` | Multi-backend graphics abstraction (Vulkan 1.3, DirectX 12, Metal 3) |
| `libs/setup` | Clean-room GDFX/XISO extractor, STFS (v4/DLC) installer, mod & Mesa Turnip installer, zero-bake world indexer |
| `apps/carview` | Main engine runtime (`carview`), GPU-driven world renderer, WebGPU/WASM shim (`webgpu/`), UI4 renderer, benchmark harness, and Android launcher-first app (`SetupActivity` + `DriveActivity`) |
| `apps/launcher` | Native SDL3 + Vulkan cross-platform GUI launcher (`shift-launcher`) with synced settings, save manager, PinyonShift import, custom radio builder, controls calibration, updater, and Android Wi-Fi Sync |
| `apps/carbake`, `apps/soundbake`, `apps/profile-import` | Optional offline car baker, engine audio baker, and save import CLI tools |
| `assets/branding` | Shift Engine vector marks, app icon, Windows `.ico`, and macOS `.icns` |
| `tests/` | Synthetic-data unit tests (`ctest -LE corpus`) and optional local-disc corpus tests |
| `tools/` | Setup, packaging (`package.py`, `android-apk.py`), local COOP/COEP web server (`serve-web.py`), benchmarks (`benchmark.py`), shader regeneration, provenance/binary checks |
| `site/` | Static documentation site generator (`python site/build.py`) and standalone WebGPU player (`site/play/`) |

## Contributing, security, and licence

- **Contributing:** Read [CONTRIBUTING.md](CONTRIBUTING.md) before opening a pull request — in particular the clean-room rule and required checks.
- **Security:** Report vulnerabilities privately via [SECURITY.md](SECURITY.md).
- **Licence:** Independently written code in this repository is licensed under the [GNU General Public License v3.0 or later](LICENSE). Third-party libraries fetched at build time are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
