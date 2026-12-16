# snow_draw_qt

Snow Draw Qt connects Snow Shot's Qt views to
[Snow Draw Engine](https://github.com/mg-chao/snow-draw-engine). Its API follows
Snow Shot's requirements.

Link the `snow_draw_qt` CMake target. The host owns the drawing runtime and can
share it across views. Declare the runtime first so it outlives the widgets.

```cpp
#include <snow_draw_qt/snow_canvas_runtime.h>
#include <snow_draw_qt/snow_canvas_widget.h>

SnowCanvasRuntime runtime;
SnowCanvasWidget canvas(runtime);
```

The host controls viewport zoom. For toolbar changes, read
`canvasStyleToolbarState()` and submit edits through `applyStyleEdit()`.
Use `setDecorationRenderAreas()` to update watermark and spotlight bounds together.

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
