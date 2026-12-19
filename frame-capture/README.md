# GameStat Frame Capture (Linux)

Native C++17 frame-event capture components for Vulkan and OpenGL (GLX/EGL), plus a Python Unix-socket collector and analyzer used by the GameStat backend.

> **Measurement contract:** this module timestamps API presentation calls. It does not measure display scan-out time or the number of frames shown to the user. Vulkan `vkQueuePresentKHR` and OpenGL `glXSwapBuffers` / `eglSwapBuffers` call intervals are application-side frame pacing signals, not display timestamps.

## Components

- `gamestat_event`: shared library that sends JSON frame events over an `AF_UNIX` datagram socket.
- `gamestat_vulkan_layer`: Vulkan layer that intercepts `vkQueuePresentKHR` (built when Vulkan development files are found).
- `gamestat_opengl_intercept`: GLX `LD_PRELOAD` interceptor for `glXSwapBuffers` (built when GLX/OpenGL development files are found).
- `gamestat_egl_intercept`: EGL `LD_PRELOAD` interceptor for `eglSwapBuffers` (built when EGL development files are found).
- `gamestat_capture` (Python): `FrameCollector` (socket receiver) and `FrameAnalyzer` (rolling FPS/frame-time statistics).

## Architecture

```text
Game process
  Vulkan: Vulkan loader -> VK_LAYER_GAMestat_frame_capture -> driver
  OpenGL: LD_PRELOAD -> glXSwapBuffers / eglSwapBuffers -> real implementation
                         |
                         | AF_UNIX SOCK_DGRAM, JSON schema 1
                         v
                /tmp/gamestat.sock (default)
                         |
                         v
             Python FrameCollector -> FrameAnalyzer -> GameStat backend
```

The native hooks and Python backend run in separate processes. Capture events are sent as best-effort Unix datagrams; the game process does not wait for the collector.

## Build dependencies (Debian)

```bash
sudo apt install build-essential cmake pkg-config libvulkan-dev \
  libx11-dev libgl-dev libegl-dev
```

Package names may vary by distribution. Vulkan, GLX, and EGL targets are detected independently; missing development files disable only the corresponding target.

## Build

From the `frame-capture/` directory:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
```

CMake options (all default to `ON`): `GAMESTAT_BUILD_VULKAN`, `GAMESTAT_BUILD_OPENGL`, `GAMESTAT_BUILD_TESTS`.

To install the built libraries and the generated Vulkan layer manifest:

```bash
cmake --install build --prefix "$HOME/.local"
```

The install step installs `libgamestat_event.so` (and any built interceptors/layer) to `<prefix>/lib` and, when the Vulkan layer is built, installs the generated manifest to `<prefix>/share/vulkan/implicit_layer.d/VkLayer_GAMestat_frame_capture.json`. The manifest's `library_path` is generated relative to the manifest location (based on the configured install lib directory).

## Python package

The Python package is defined by `pyproject.toml` (`gamestat-frame-capture`, Python >= 3.10). The GameStat backend installs it through `back/uv sync` (editable path dependency). To install it standalone from `frame-capture/`:

```bash
python3 -m pip install .
```

Run the local demo collector (start it before launching a captured game):

```bash
python3 examples/python_demo.py
```

## Vulkan capture

The Vulkan layer manifest template is `manifests/VkLayer_GAMestat_frame_capture.json.in`. CMake generates `VkLayer_GAMestat_frame_capture.json` during configuration and installs it with `cmake --install` when the Vulkan layer is built.

The generated/installed manifest contains the layer name (`VK_LAYER_GAMestat_frame_capture`), the installed `library_path`, and the enable/disable environment variables (`GAMESTAT_VULKAN_CAPTURE` / `DISABLE_GAMESTAT_VULKAN_CAPTURE`).

With the manifest installed in a location scanned by the Vulkan loader (for example `~/.local/share/vulkan/implicit_layer.d`), enable capture for a process:

```bash
GAMESTAT_VULKAN_CAPTURE=1 your-vulkan-game
```

To use a manifest from a custom location, point the loader at the directory containing the manifest:

```bash
VK_ADD_LAYER_PATH=/path/to/manifest-directory \
GAMESTAT_VULKAN_CAPTURE=1 your-vulkan-game
```

Set `GAMESTAT_SOCKET=/path/to/socket` if the collector is not using the default `/tmp/gamestat.sock`.

## OpenGL capture

GLX:

```bash
GAMESTAT_SOCKET=/tmp/gamestat.sock \
LD_PRELOAD="$PWD/build/libgamestat_opengl_intercept.so" your-glx-game
```

EGL:

```bash
GAMESTAT_SOCKET=/tmp/gamestat.sock \
LD_PRELOAD="$PWD/build/libgamestat_egl_intercept.so" your-egl-game
```

Use the interceptor that matches the application's swap path. Preloading both interceptors at once is not recommended. Applications that use unusual dispatch, statically linked GL, or protected runtimes may not be intercepted by `LD_PRELOAD`.

## Event schema

Each intercepted call sends one JSON datagram (schema `1`):

```json
{
  "schema": 1,
  "api": "vulkan",
  "event": "queue_present",
  "call_start_ns": 123456789000,
  "call_end_ns": 123456790000,
  "result": 0,
  "presented_swapchain_count": 1,
  "source_id": 12345,
  "pid": 1234,
  "clock": "monotonic_raw"
}
```

Fields:

- `api` / `event`: `vulkan` + `queue_present`, `opengl-glx` + `swap_buffers`, or `opengl-egl` + `swap_buffers`.
- `call_start_ns` / `call_end_ns`: nanoseconds from `CLOCK_MONOTONIC_RAW` (monotonic, not wall-clock). `FrameAnalyzer` uses `call_start_ns` intervals.
- `call_end_ns - call_start_ns`: CPU-side duration of the intercepted call, not GPU execution time.
- `result`: Vulkan `VkResult` value; EGL reports `1` for success and `0` for failure; GLX reports `0`.
- `presented_swapchain_count`: Vulkan swapchain count from `vkQueuePresentKHR`; GLX/EGL report `1`.
- `source_id`: Vulkan queue pointer value; GLX drawable; EGL surface pointer value.
- `pid`: process ID of the captured process.

## Limitations

- Vulkan capture reports application `vkQueuePresentKHR` calls. Present mode, queueing, compositor behavior, dropped frames, and multiple swapchains affect how closely this corresponds to displayed frames.
- GLX/EGL capture reports swap-buffer calls. It does not provide a display-completion timestamp.
- The implementation does not use `VK_GOOGLE_display_timing`, `VK_KHR_present_wait`, DRM/KMS page-flip events, or vendor display-timing extensions.
- OpenGL interception is implemented for GLX and EGL swap entry points only.
- Events are best-effort Unix datagrams. If no collector is listening, events are dropped and capture does not block the application.
- `fps_1_low` / `fps_01_low` are derived as `1000 / percentile(frame_interval_ms)` over the rolling window (99th/99.9th percentile). Other tools may define low-FPS metrics differently.
- The first intercepted frame in a stream establishes a baseline; FPS statistics are produced after the next frame interval is observed.
