<p align="center">
  <a href="https://xjuanfxx.github.io/flinch/"><img src="docs/brand/flinch-banner.webp" alt="Flinch — random jolts for After Effects" width="100%"></a>
</p>

<p align="center">
  <a href="../../releases/latest"><b>Download the latest release</b></a> ·
  <a href="https://xjuanfxx.github.io/flinch/">Website and promo</a> ·
  <a href="INSTALL.md">Install guide</a> ·
  <a href="#building">Build from source</a>
</p>

Flinch is an After Effects effect that adds short, random, involuntary-looking
jolts to a layer: blur, color, light, scale, slide and time "twitches" that fire
on their own and fade in and out over a few frames.

> **Educational project.** Flinch was built to learn how this kind of effect
> works and how to write a modern After Effects plugin. It is an independent
> implementation and is **not affiliated with, endorsed by or derived from the
> code of** Video Copilot or its *Twitch* plugin. See [Disclaimer](#disclaimer).

## Features

- Six operators, switched on individually under **Enable**:
  **Blur**, **Color**, **Light**, **Scale**, **Slide** (with RGB split) and **Time**.
  Each has its own controls under **Operator Controls** (tint, holdout, transfer
  mode, lens blur, colorize, light
  behaviour, scale origin, slide direction and spread, time direction…) and its
  own unique seed.
- Global **Amount** and **Speed**, plus a **Behaviour** group: Ease In/Out,
  Border mode (Mirror, Tile, Transparent, Stretch Edges, Expand), Show Twitch Only,
  Seed and Randomize Minimum.
- Three looks, in the **Style** menu:
  - **OG Twitch** (the default): the timing, directions and render order of Twitch.
  - **Modern**: jolts that overshoot and settle like a spring, motion blur that follows
    the real path, an RGB Split that spreads into a rainbow and a Light that blooms.
    **Lens Look** sets how much of that comes from a lens; at 0 only the movement stays.
  - **Classic**: Flinch's own first look, the one of versions up to 0.2.
- Deterministic randomness: the same seed always gives the same result, so
  renders are repeatable.
- Motion blur for Slide and Scale with constant cost per pixel, regardless of
  how far the content moves.
- GPU rendering through the framework After Effects uses: **CUDA** (NVIDIA)
  or **OpenCL** (AMD/Intel) on Windows, **Metal** on macOS. **Render Using**
  chooses **GPU (CPU fallback)** or **CPU Only**; when the project renders on
  the CPU, or the GPU kernels cannot load, Flinch falls back to the CPU.
- Reads your old Twitch presets: the **Convert...** button makes
  [Flinch copies](INSTALL.md#using-your-twitch-presets) of them with the same values,
  keyframes and expressions, and can apply one right away.
- 8, 16 and 32-bit (float) color, SmartFX, multi-frame rendering.
- Windows (x64) and macOS (universal: Apple Silicon + Intel).

## Compatibility

| Platform | Status |
|---|---|
| After Effects 2026 and 2027, Windows x64 | Tested |
| After Effects 2022–2025, Windows x64 | Expected to work, not tested |
| After Effects 2022+, macOS (Apple Silicon / Intel) | Builds and passes tests in CI; not tested inside After Effects yet |

Current version: **0.4.0**. Details in [INSTALL.md](INSTALL.md#compatibility).

### macOS testers wanted

Flinch is made on Windows, so nobody has confirmed yet how this version behaves inside After
Effects on a Mac. If you have one, try these and
[tell us how it went](https://github.com/xjuanfxx/flinch/issues/new?template=bug_report.yml), also if everything works:

1. Flinch loads and renders, with **Render Using** on GPU and on CPU.
2. **Convert...** opens, and with a single Twitch preset **Apply it now** puts it in place of
   that Flinch.
3. One undo brings back what you had.

Your Mac's chip and your After Effects version help a lot.

## Reporting a bug

Press **Found a Bug?** at the end of the effect's panel. It opens
[a new issue](../../issues/new?template=bug_report.yml) with your versions and the state of
the GPU filled in; you review it and tell what happened before sending anything.

## Project layout

| Path | Contents |
|---|---|
| `core/include/flinch_core.h` | Timing and randomness: when each twitch fires and how strong it is. No After Effects dependency. |
| `core/include/flinch_render.h` | Pixel processing (zoom, slide, blur, light, color) on float images. No After Effects dependency. |
| `plugin/` | The After Effects adapter: parameters, PiPL resource, SmartFX pre-render/render, and the panel's buttons (`Support.cpp`). |
| `plugin/gpu/` | GPU kernels written once (`flinch_kernels.inc`) plus the CUDA, OpenCL and Metal backends. |
| `installer/` | The installers: `windows/` is a program of its own (its wordmark is moved by Flinch's engine) and `macos/` makes a `.pkg`. |
| `tests/` | Unit tests for the core, the renderer, the Windows setup and the preset converter (needs Node.js). |
| `tools/` | `flinch_curves` (dump per-frame state as CSV), `plot_curves.py` (plot it as SVG), `bench_render` (performance), `gpu_check` (run the GPU kernels and compare them with the CPU, or time them with `--time`, Windows), `render_frames` (render Flinch over a still image), `banner_art.py` + `make_banner.py` (draw the banner and animate its wordmark with Flinch), `make_setup_art.py` (the artwork of the installers). |
| `docs/behaviour.md` | How the effect behaves: timing, randomness and each operator. |
| `scripts/` | Install scripts for Windows and macOS, and `Convert Twitch Presets.jsx`, which runs inside After Effects and is also built into the plugin. |
| `docs/brand/` | Logo and banner: `flinch-icon.svg` (source), PNG icons at 256 and 1024 px, `flinch-banner.png` (still) and `flinch-banner.webp` (animated, rendered with Flinch itself). |

## Building

Requirements: CMake 3.20+, a C++17 compiler (Visual Studio 2022 on Windows,
Xcode command line tools on macOS) and the
[Adobe After Effects SDK](https://developer.adobe.com/after-effects/), which is
not included in this repository: download it from Adobe and point CMake to its
`Examples` folder (the one with `Headers/`, `Util/` and `Resources/`):

```sh
cmake -S . -B build -DAE_SDK_DIR=/path/to/AfterEffectsSDK/Examples
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Output:

- Windows: `build/Release/Flinch.aex`, and `build/Release/Flinch-Setup.exe` with the plugin inside
- macOS: `build/Flinch.plugin` (universal binary); `installer/macos/pkg.sh build/Flinch.plugin Flinch.pkg`
  makes the installer

To work on the look of the Windows setup, build `FlinchSetupPreview`: the same window as a
rehearsal, which installs nothing.

**CUDA kernels (Windows).** They are compiled to PTX with `nvcc` from CUDA 12.8.
CMake looks for it in `CUDA_PATH` or `%USERPROFILE%\Tools\cuda-12.8`; the
standalone `cuda_nvcc` and `cuda_cudart` archives from NVIDIA's redistributables
are enough, no full toolkit install. Without `nvcc` the build still succeeds and
CUDA projects render Flinch on the CPU. OpenCL and Metal kernels need no extra
tools: they are compiled by the driver at runtime.

To check the GPU kernels on a Windows machine without After Effects:

```sh
build/Release/gpu_check
```

The `AE_SDK_DIR` environment variable, or a copy of those three folders in
`third_party/ae_sdk/` (ignored by git), work too. Without the SDK, CMake still
builds and tests the core and the tools, and skips the plugin.

Every push is also built and tested on GitHub Actions for both platforms; the
plugins and the installers can be downloaded from the run's artifacts.

## Installing

Each [release](../../releases) has an installer for Windows (`Flinch-Setup.exe`) and
another for macOS (`Flinch.pkg`), and the plugin on its own. The step-by-step guide
(including manual install and compatibility) is in [INSTALL.md](INSTALL.md). From a
source build:

**Windows** (asks for administrator rights, since the plug-ins folder is in
Program Files):

```powershell
pwsh -ExecutionPolicy Bypass -File scripts/install.ps1
```

**macOS**:

```sh
sh scripts/install-mac.sh /path/to/Flinch.plugin
```

Then restart After Effects and apply **Effect › Flinch › Flinch**.

## Author

Flinch is made by [xjuanfxx](https://github.com/xjuanfxx).

## License

Flinch is open source under the [MIT License](LICENSE). The Inter font used by the Windows installer
has its own license, the [SIL Open Font License](installer/windows/fonts/Inter-OFL.txt).

## Disclaimer

- **Purpose.** This project was made to learn: studying how a "twitch"-style
  effect behaves and practising After Effects plugin development. It is provided as is, without warranty of any kind.
- **No affiliation.** *Twitch* is a product of Video Copilot. *After Effects*
  is a trademark of Adobe. Flinch is not affiliated with or endorsed by either
  company.
- **Independent implementation.** Flinch does not contain code, assets or
  binaries from Video Copilot's Twitch. Its behaviour (timing, ranges,
  formulas) is described in `docs/behaviour.md`, and the implementation was
  written from that description.
- **Adobe SDK.** The After Effects SDK is not part of this repository; each
  developer downloads it from Adobe under Adobe's license terms.
- **Use responsibly.** If you own a licence for the original plugin, respect
  its terms. Do not use this project to circumvent anyone's licensing.
