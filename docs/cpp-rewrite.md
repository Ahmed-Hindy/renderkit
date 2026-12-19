# Native C++20 / Qt 6 Build Guide

RenderKit's native C++20 and Qt 6 implementation is merged into `main` alongside the legacy Python package (`src/renderkit/`). The native executable provides both the desktop GUI and the headless VFX pipeline CLI (`RenderKit --help`).

## Building from Source

The Windows and Linux presets use a pinned vcpkg baseline (`vcpkg.json` / `vcpkg-configuration.json`) with OpenImageIO (FreeType + OpenColorIO), Qt 6, and GoogleTest. macOS uses Homebrew dependencies (`qt@6`, `openimageio`, `opencolorio`, `spdlog`, `googletest`, `ffmpeg`).

### Windows (MSVC + vcpkg)

Start an x64 Visual Studio developer shell with a recent MSVC toolset, then set `VCPKG_ROOT` **after** entering that shell:

```powershell
$env:VCPKG_ROOT = 'C:\vcpkg'
cmake --preset default
cmake --build --preset default --parallel
ctest --preset default --output-on-failure
```

Use `--preset debug` for a debug build (`build/cpp-debug/RenderKit.exe`). CMake stages the bundled OCIO configuration, studio presets, and (when present) `vendor/ffmpeg/windows` next to the executable. Configure a vcpkg binary cache to reuse compiled dependencies across builds.

### Linux (vcpkg dynamic)

```bash
cmake --preset linux
cmake --build --preset linux --parallel
ctest --preset linux --output-on-failure
```

For an installed package, launch `./renderkit` from the package directory; the launcher script sets the library path needed by Qt's desktop plugin. A system font such as DejaVu Sans is used for burn-ins, slates, watermarks, and contact-sheet labels.

### macOS (Homebrew)

```bash
brew install cmake ninja qt@6 openimageio opencolorio spdlog googletest ffmpeg
cmake --preset macos
cmake --build --preset macos --parallel
ctest --preset macos --output-on-failure
```

## Test Coverage & CI

The native CTest suite runs 10 targets across Windows, Linux, and macOS in GitHub Actions (`.github/workflows/cpp-rewrite.yml`):

- `native_foundation`, `native_gtest`, `native_logging`, `native_cache`
- `native_ui_foundation`, `native_qt`, `native_window`
- `native_encoder`, `native_vfx_pipeline`, `native_cli`

Formatting is enforced with `clang-format-17` and shell scripts are checked with `shellcheck`.

## Native Draft Releases

The `Native release (draft)` workflow (`.github/workflows/native-release.yml`) can be dispatched manually from `main` with a tag such as `native-v2.0.0-rc.1`. It runs the full Windows, Linux, and macOS build/test/package matrix, verifies all three platform ZIPs (`RenderKit-windows.zip`, `RenderKit-linux.zip`, `RenderKit-macos.zip`), generates `SHA256SUMS`, and creates a draft prerelease on GitHub for review before publishing.
