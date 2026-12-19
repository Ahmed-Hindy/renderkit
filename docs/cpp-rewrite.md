# Native rewrite (in progress)

The `rewrite/cpp-qt` branch contains an experimental C++20 and Qt 6 implementation alongside the existing Python application. The Python package remains the supported implementation until feature parity, cross-platform tests, and packaging have been verified.

The native build uses a pinned vcpkg baseline. The Qt overlay disables the optional Windows Vista/11 style plugin because it requires a newer Windows SDK; RenderKit uses Qt's Fusion style. OpenImageIO is built with FreeType and OpenColorIO support.

On Windows, start an x64 Visual Studio developer shell with a recent MSVC toolset, then set `VCPKG_ROOT` **after** entering that shell. For example, if vcpkg is installed at `C:\vcpkg`:

```powershell
$env:VCPKG_ROOT = 'C:\vcpkg'
cmake --preset debug
cmake --build --preset debug --parallel
ctest --preset debug --output-on-failure
```

Visual Studio's developer environment may set `VCPKG_ROOT` to its own bundled copy; use the pinned checkout instead. CMake stages the bundled OCIO configuration and, when present, `vendor/ffmpeg/windows` next to the executable. The first vcpkg build can take substantial time and disk space; configure a vcpkg binary cache to reuse compiled dependencies.

The native executable is `build/cpp-debug/RenderKit.exe`. It is a development build, not yet a release package. Full GUI and pipeline parity and cross-platform deployment still require validation before the Python implementation is removed.

On Linux, use the `linux` configure, build, and test presets. They use a dynamic vcpkg triplet so the application can be packaged with shared libraries. For an installed package, launch `./renderkit` from the package directory; the launcher sets the library path needed by Qt's desktop plugin. A system font such as DejaVu Sans is needed for burn-ins and contact-sheet labels.

## Verification and remaining work

- The Windows release preset builds and its native tests cover sequence detection, settings, logging, EXR metadata and layers, color conversion, contact sheets, burn-ins, Qt widgets, and FFmpeg encoding. A GUI integration test also loads a synthetic EXR sequence and converts it to MP4 when FFmpeg is available. A staged Windows application has been smoke-tested with its bundled FFmpeg.
- Fullscreen preview tests cover cursor-anchored zoom, fit, close, and copying the image when clipboard support is available. Encoder failure tests cover bounded stderr diagnostics, early exit, destination preservation, and temporary-output cleanup. These checks pass on Windows and Linux.
- Conversion prefetching uses a fixed pool of worker threads with a bounded number of prepared frames. Regression checks compare sequential and parallel decoded output and verify cancellation and worker read errors preserve an existing destination.
- The main window now follows the Python GUI's preview/log column, four inspector tabs, bottom command deck, labels, control ranges, default overlay settings, Help menu, reset action, and responsive breakpoints. All four tabs have been rendered against the Python reference on Windows. The preview region matches pixel-for-pixel in the empty-state comparison; small inspector rendering differences remain between Python Qt 6.8 and native Qt 6.11. This is not a claim of complete pixel-level or interaction parity in every state.
- A shared multilayer EXR sequence was used to compare the loaded window, depth AOV, contact sheet, burn-ins, compact layout, and fullscreen view. Native fullscreen includes the Python resolution and zoom readouts, Copy Image, and Close. Native intentionally keeps the selected frame when preview options change and renders depth tiles in grayscale. Automated conversion checks cover invalid outputs, completion, and cancellation through the window.
- The Linux native build passed all eight test targets in Debian. The installed bundle started in a separate network-isolated Debian container, and also stayed running under Xvfb with the XCB platform plugin. Interactive desktop use and compatibility with older Linux distributions remain unverified. The reusable source archive cache is under `build/vcpkg-downloads`; the build container and volume are named `renderkit-cpp-linux-20261112`.
- The experimental native CI workflow passed its Windows, Linux, and formatting jobs on GitHub for commit `60d4b51`. Manual desktop interaction, remaining GUI and processing parity, release automation, and the full planned test matrix are outstanding. Keep the Python application and existing release workflows until those checks pass.

## Native draft releases

The `Native release (draft)` workflow can be dispatched manually from a revision containing the native rewrite. Supply a tag such as `native-v2.0.0-rc.1`. It reuses the native build, test, and package jobs, requires both platform ZIPs, generates `SHA256SUMS`, and creates a draft prerelease targeted at the selected revision. Existing tags or releases cause a failure. Review and publish the draft separately.

This workflow has passed local YAML, shell syntax, and tag-validation checks; its remote draft-creation step has not been run yet.
