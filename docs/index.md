# RenderKit

RenderKit is a native C++20/Qt6 image-sequence and video toolkit for VFX workflows, with the legacy Python package (`src/renderkit/`) kept alongside it.
The desktop app is the main end-user path; these docs focus on CLI automation, native builds, pipeline integration, and the legacy Python API reference.

## Where To Start

- Use the project README for the desktop GUI workflow and release downloads.
- Use the [Usage Guide](usage.md) for CLI recipes, studio presets, and option tables.
- Use the [Native C++ Build Guide](cpp-rewrite.md) to build and test the C++20/Qt6 executable from source.
- Use the API reference when embedding the legacy Python package in another tool.

## CLI Highlights

- Convert EXR, TIFF, PNG, and JPEG sequences to MP4, MOV, or MKV.
- Read common Houdini, Maya, and generic frame-pattern styles.
- Recursively batch-convert sequence trees with CSV and JSONL manifests.
- Replace source frame sequences with verified review MP4s and JSONL audit records.
- Ingest videos to OpenEXR plate sequences (`video-to-exr`), transcode videos (`transcode`), and generate scaled proxies (`proxy`).
- Convert a single EXR layer/AOV or generate multi-AOV contact sheet movies and still grids.
- Apply `$OCIO` Display/View transforms, built-in color presets, and Exposure/Gamma grading.
- Add 6-zone HUD burn-ins, intro slates, text/tiled watermarks, and audio tracks.
- Choose H.264, 10-bit H.265/HEVC (`hevc_10bit`), AV1 (`libaom-av1`, plus `libsvtav1` on Linux/macOS — Windows FFmpeg builds fall back to `libaom-av1`), ProRes (`prores_422`, `prores_hq`, `prores_4444`), or DNxHR codecs.
- Share JSON studio presets via `--preset` and `RENDERKIT_PRESET_PATH`.

## Quick Commands

Launch the desktop UI (native executable):

```bash
RenderKit ui
```

Convert a sequence with a studio preset:

```bash
RenderKit convert-exr-sequence render.%04d.exr output.mp4 --fps 24 --preset studio_dailies
```

Generate a multi-AOV contact sheet movie:

```bash
RenderKit convert-exr-sequence render.%04d.exr contact_sheet.mp4 --contact-sheet --cs-columns 4
```

Generate a still contact sheet:

```bash
RenderKit contact-sheet render.%04d.exr contact_sheet.jpg --columns 4
```

Ingest a video to an EXR plate sequence:

```bash
RenderKit video-to-exr plate.mov plates/shot.%04d.exr --start-frame 1001
```

Batch-convert all EXR sequences below a show or shot folder:

```bash
RenderKit batch-convert ./shots --out _review_mp4s --fps 24 --overwrite
```

Dry-run a safe replacement cleanup before deleting source frames:

```bash
RenderKit replace-sequence-with-mp4 render.%04d.exr review.mp4 --verify --delete-source --dry-run
```

## Legacy Python Source Checkout

```powershell
git clone https://github.com/Ahmed-Hindy/renderkit.git
cd renderkit
uv sync
uv run renderkit --help
```

The legacy Python package targets Python 3.13.x from VFX Platform CY2026.
