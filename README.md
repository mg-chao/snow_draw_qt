# snow_draw_qt

Snow Draw Qt provides the Qt canvas, input handling, rendering, demo and tests
for [Snow Draw Engine](https://github.com/mg-chao/snow-draw-engine).
Link the `snow_draw_qt` CMake target and include
`<snow_draw_qt/snow_canvas_widget.h>` to use the widget.

## Build in Snow Apps

The [Snow Apps workspace](https://github.com/mg-chao/snow-apps) supplies the
shared CMake modules, pixel buffer, Ant Design Qt, test fixtures and Qt/OpenCV
toolchain. From its root, initialize the submodules and build the canvas.

```powershell
git submodule update --init --recursive
./scripts/bootstrap.ps1
./scripts/build.ps1 -Preset windows-msvc-debug -Target snow_draw_qt
./scripts/build.ps1 -Preset windows-msvc-debug -Target snow-canvas-abi-layout-tests
ctest --preset test-windows-msvc-debug -R '^snow-canvas-abi-layout-tests$' --output-on-failure
```

The default engine path is `../snow-draw-engine`. The Qt build uses the
`snow-draw-engine-c` header and links Snow Shot's Rust bundle when available.
When configuring the Qt project directly, use `SNOW_DRAW_ENGINE_DIR` to select
another engine checkout. The CMake build then compiles the C API from that workspace.

See [LICENSE](LICENSE) and [COPYRIGHT](COPYRIGHT) for the Apache-2.0 terms.
