# RenderKit

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Documentation](https://img.shields.io/badge/docs-mkdocs-blue)](https://Ahmed-Hindy.github.io/renderkit/)

RenderKit is a native C++20/Qt6 desktop app and headless CLI for VFX review movies, plate ingest, and transcoding.
Open an image sequence, choose the review settings you need, and click **Convert** (use the `video-to-exr` or `transcode` CLI commands for video inputs).

![RenderKit desktop UI screenshot](docs/images/renderkit-ui-screenshot.png)

_RenderKit converting an image sequence to MP4._

## Get The App

1. Download the latest RenderKit archive for Windows, Linux, or macOS from [GitHub Releases](https://github.com/Ahmed-Hindy/renderkit/releases).
2. Unzip it.
3. Run the RenderKit executable:

```powershell
# Windows
RenderKit\RenderKit.exe

# Linux
./RenderKit/renderkit

# macOS
./RenderKit/RenderKit
```

Each release bundle includes portable FFmpeg and a bundled OpenColorIO configuration.

## Basic Workflow

1. Open RenderKit (or launch via `RenderKit ui [--input <path>] [--preset <name>]`).
2. Drop a file or folder into the window or click **Browse**.
3. Check the detected sequence, frame range, FPS, and output path.
4. Configure color management (OCIO Display/View, Exposure/Gamma), overlays (6-zone HUD burn-ins, intro slate, watermark), contact sheet, or encoding presets as needed.
5. Click **Convert**.

When the render finishes, use **Play Result** or **Open Output Folder**.

## What It Can Make

- Review movies from EXR, TIFF, PNG, and JPEG sequences (single-layer and multi-layer AOV contact sheets).
- **Editorial & delivery codecs**: H.264, 10-bit H.265/HEVC (`hevc_10bit`), AV1 (`libaom-av1`, plus `libsvtav1` on Linux/macOS — Windows FFmpeg builds fall back to `libaom-av1`), Apple ProRes (`prores_422`, `prores_hq`, `prores_4444`), and Avid DNxHR (`dnxhr_hq`, `dnxhr_hqx`), with optional audio muxing.
- **Color pipeline**: `$OCIO` config support, Display/View transforms, Exposure/Gamma grading, and built-in presets.
- **VFX overlays**: 6-zone HUD burn-ins (frame, layer, FPS, custom metadata), intro slates, and single or tiled watermarks.
- **Pipeline CLI & DCC hooks**: Headless batch conversion with manifests, safe sequence replacement with `ffprobe` verification, video-to-EXR plate ingest, video transcoding/proxies, JSON studio presets (`presets/`), and Houdini/Nuke hooks (`integrations/`).

## Legacy Python Package

The original Python package (`src/renderkit/`) remains available as a legacy option for source checkouts and Python API consumers:

```bash
uv sync
uv run renderkit --help
```

## More Documentation

For command-line recipes, automation, native C++ build instructions, environment variables, and legacy Python API usage, see the [full documentation](https://Ahmed-Hindy.github.io/renderkit/).
