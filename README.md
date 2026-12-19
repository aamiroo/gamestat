<div align="center">
  <img src="gamestat.png" alt="GameStat logo" width="400" />
  <br />
  <b>GameStat</b>
</div>

<p align="center">
  <strong>Linux Gaming Performance Monitor</strong>
  <br />
  Monitor your hardware. Understand your performance.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Platform-Linux-blue?style=flat-square" alt="Linux" />
  <img src="https://img.shields.io/badge/Backend-Python-yellow?style=flat-square" alt="Python" />
  <img src="https://img.shields.io/badge/Frontend-C%2B%2B-blue?style=flat-square" alt="C++" />
  <img src="https://img.shields.io/badge/Rendering-Vulkan-red?style=flat-square" alt="Vulkan" />
  <img src="https://img.shields.io/badge/License-GPL--3.0-blue?style=flat-square" alt="GPL-3.0" />
</p>

<p align="center">
  <img src="image.png" alt="GameStat Overlay" />
</p>

## Overview

**GameStat** is an open-source performance monitoring overlay designed specifically for Linux gaming.

It provides real-time hardware telemetry through a compact, gaming-oriented interface, allowing players to monitor system performance without leaving their games.

Built with a modular architecture, GameStat combines a Python-based monitoring backend with a native C++ rendering frontend and a dedicated frame capture module.

The project focuses on lightweight operation, responsive updates, and extensibility across Linux gaming environments.

## Features

### Hardware Monitoring

- Real-time CPU temperature and utilization.
- RAM usage, available memory, and total memory.
- NVIDIA GPU telemetry: temperature, utilization, VRAM, memory controller utilization, graphics clock, and power consumption.
- GPU selection with NVIDIA priority and Intel integrated graphics fallback.
- Intel integrated graphics identification and status display when selected (telemetry not yet implemented).

### FPS Monitoring

- Real-time FPS monitoring.
- Frame capture and analysis.
- Average FPS (AVG).
- 1% Low FPS.
- 0.1% Low FPS.
- In-game FPS display.

### Overlay

- Compact, gaming-oriented monitoring interface.
- Vulkan-based rendering.
- Automatic window sizing based on displayed content.
- Movable overlay with adjustable window position.
- Fixed window dimensions after initialization.
- Color-coded hardware metrics.
- Dark interface designed to minimize screen obstruction.
- Asynchronous telemetry updates.
- Stale-data detection when backend updates stop.
- Configuration-based metric visibility.

### Configuration

- Enable or disable individual hardware metrics.
- Simple configuration file.
- Choose the screen corner the overlay is placed in.
- Changes are picked up while the overlay is running (on the next telemetry update, about once per second); no restart is needed.
- User config: `$XDG_CONFIG_HOME/gamestat/config` (default `~/.config/gamestat/config`), which takes precedence over the project `config/config` file when present.
- Default values for missing or invalid settings.
- Extensible configuration system for future customization.

### System Architecture

- Modular Python and C++ architecture.
- Automatic backend startup.
- Asynchronous frontend/backend communication.
- Automatic backend crash detection and recovery with limited restart attempts and progressive retry delays.
- Dedicated frame capture and analysis components.
- Designed for low resource consumption.

## Hardware Metrics

| Component  | Monitored Metrics |
| ---------- | ----------------- |
| CPU        | Temperature, utilization |
| RAM        | Total, used, available, usage percentage |
| NVIDIA GPU | Temperature, utilization (when an NVIDIA GPU is selected) |
| VRAM       | Total, used, free, usage percentage (NVIDIA telemetry) |
| GPU        | Memory controller utilization, graphics clock, power consumption (NVIDIA telemetry) |
| Intel integrated GPU | Detection and status display when selected (telemetry not yet implemented) |

## Architecture

GameStat consists of three main components.

### 1. Python Backend

Responsible for collecting hardware telemetry and providing structured monitoring data.

**Technologies:**

- Python 3.13+
- psutil
- NVIDIA Management Library (NVML)
- nvidia-ml-py

### 2. C++ Frontend

Responsible for rendering the overlay and displaying real-time system statistics.

**Technologies:**

- C++17
- Vulkan
- GLFW
- Dear ImGui
- CMake

### 3. Frame Capture Module

A dedicated component for collecting and analyzing frame-related data.

It includes native capture components and a Python interface for frame collection and analysis.

The module intercepts graphics API presentation calls, including Vulkan and OpenGL, and calculates FPS using timestamps from consecutive presentation events.

Average FPS, Frame Time, 1% Low, and 0.1% Low are calculated using a rolling 10-second sampling window.

FPS calculations are covered by automated unit tests and have been tested with Vulkan applications. The implementation is working, although exact accuracy against physically displayed frames has not yet been independently established.

Measurements represent application-side presentation timing and may differ from actual displayed frame rates due to VSync, compositors, and presentation behavior.

## Requirements

### Operating System

- Linux
- X11 is the primary target for the current implementation.
- Window manager and compositor behavior may affect overlay compatibility.

### Backend

- Python 3.13+
- uv

NVIDIA GPU telemetry requires a compatible NVIDIA GPU, driver, and NVML support.

The application can also run with Intel integrated graphics fallback or without a supported GPU (GPU telemetry unavailable).

### Frontend

- C++17 compatible compiler
- CMake
- pkg-config
- Vulkan development libraries
- GLFW 3.4+
- Dear ImGui source code with GLFW and Vulkan backends

The existing `imgui/` directory must contain the Dear ImGui sources and matching Vulkan backend implementation.

### Graphics

- Vulkan-compatible graphics driver
- Vulkan loader and development libraries

## Installation

### Build from Source

The following instructions describe the current development installation workflow.

#### 1. Clone the repository

```bash
git clone --recurse-submodules https://github.com/aamiroo/gamestat.git
cd gamestat
```

#### 2. Run the installer

```bash
chmod +x install.sh gamestat
./install.sh
```

The installer checks the system, asks (yes/no) before installing system packages or uv, sets up the backend, builds the overlay and the frame capture module, registers the Vulkan layer, creates your configuration in `~/.config/gamestat/config` and installs the `gamestat` command in `~/.local/bin`.

Use `./install.sh --yes` to answer "yes" to every question. It is safe to run again; your configuration is never overwritten.

If you prefer to install everything yourself, follow the manual steps below instead.

### Manual Installation

#### 1. Install system dependencies

On Debian-based distributions:

```bash
sudo apt update

sudo apt install \
    build-essential \
    cmake \
    pkg-config \
    libvulkan-dev \
    vulkan-tools \
    libglfw3-dev
```

Verify Vulkan availability:

```bash
vulkaninfo --summary
```

#### 2. Install uv

Install [uv](https://docs.astral.sh/uv/) if it is not already available.

#### 3. Install backend dependencies

```bash
cd back
uv sync
cd ..
```

The Python backend and its dependencies are managed through uv. This also installs the frame capture Python package.

#### 4. Build the frontend

From the project root:

```bash
cmake -S front -B front/build -DCMAKE_BUILD_TYPE=Release

cmake --build front/build -j"$(nproc)"
```

The frontend executable is generated at:

```text
front/build/game_stat_overlay
```

#### 5. Build the frame capture module

```bash
cmake -S frame-capture -B frame-capture/build -DCMAKE_BUILD_TYPE=Release

cmake --build frame-capture/build -j"$(nproc)"
```

Build it in its final location. The libraries store the path of the build directory, so rebuild after moving or renaming `frame-capture`.

#### 6. Register the Vulkan layer

If you install the frame-capture build with CMake (`cmake --install frame-capture/build --prefix "$HOME/.local"`), CMake installs the generated `VkLayer_GAMestat_frame_capture.json` manifest to `~/.local/share/vulkan/implicit_layer.d/`. The generated manifest is based on `frame-capture/manifests/VkLayer_GAMestat_frame_capture.json.in` and its `library_path` is set relative to the manifest install location.

For a manual build-directory setup (no `cmake --install`), create a manifest that points to the built layer library. The manifest fields must match the template (`name`, `type`, `library_path`, `api_version`, `implementation_version`, `description`, `functions`, `enable_environment`, `disable_environment`):

```bash
PROJECT_ROOT="$(pwd)"

mkdir -p ~/.local/share/vulkan/implicit_layer.d

cat > ~/.local/share/vulkan/implicit_layer.d/VkLayer_GAMestat_frame_capture.json <<EOF
{
  "file_format_version": "1.2.0",
  "layer": {
    "name": "VK_LAYER_GAMestat_frame_capture",
    "type": "GLOBAL",
    "library_path": "${PROJECT_ROOT}/frame-capture/build/libgamestat_vulkan_layer.so",
    "api_version": "1.3.0",
    "implementation_version": "1",
    "description": "GameStat frame timing capture layer",
    "functions": {
      "vkGetInstanceProcAddr": "vkGetInstanceProcAddr",
      "vkGetDeviceProcAddr": "vkGetDeviceProcAddr",
      "vkNegotiateLoaderLayerInterfaceVersion": "vkNegotiateLoaderLayerInterfaceVersion"
    },
    "enable_environment": {
      "GAMESTAT_VULKAN_CAPTURE": "1"
    },
    "disable_environment": {
      "DISABLE_GAMESTAT_VULKAN_CAPTURE": "1"
    }
  }
}
EOF
```

Replace `library_path` with the actual path to `libgamestat_vulkan_layer.so` if your build directory is different. If the build directory is moved or rebuilt in a different location, update the manifest or reinstall it.

## Running GameStat

Launch the overlay on its own:

```bash
./front/build/game_stat_overlay
```

The frontend automatically starts the Python backend and receives hardware telemetry.

> GameStat resolves project resources and backend paths dynamically, eliminating the need for hardcoded project paths.
>
> The executable must stay inside the project (`front/build/`). If you move it, set `GAMESTAT_ROOT` to the project folder.

### Running a Game

The `gamestat` command starts the overlay, enables frame capture and launches the game. When the game exits, it closes the overlay if it started it.

```bash
gamestat ./your-game
```

Steam (Launch Options):

```text
gamestat %command%
```

Without the installer, run `./gamestat` from the project folder or link it into a folder in your `PATH`.

### Showing FPS Manually

Start the overlay first, then launch the game with frame capture enabled.

Vulkan games:

```bash
GAMESTAT_VULKAN_CAPTURE=1 ./your-game
```

OpenGL games (GLX):

```bash
LD_PRELOAD="$PWD/frame-capture/build/libgamestat_opengl_intercept.so" ./your-game
```

Without a running game, the FPS values show `--`.

## Configuration

GameStat provides a simple configuration file for controlling which hardware metrics are displayed in the overlay.

An example configuration is provided as `config/config-example`.

The installer copies it to `~/.config/gamestat/config`. GameStat reads that file first and falls back to `config/config` in the project.

To create it manually:

```bash
mkdir -p ~/.config/gamestat
cp config/config-example ~/.config/gamestat/config
```

Open the configuration file and set each metric to `true` or `false`:

```ini
[display]
cpu-use=true
cpu-temp=true
ram-use=true
gpu-use=true
gpu-temp=true
gpu-power=true
gpu-clock=true
gpu-mem-ctrl=true
vram=true
fps=true
fps-history=true
position=top-left
```

- `true`: Display the metric.
- `false`: Hide the metric.
- `position`: Screen corner of the overlay: `top-left`, `top-right`, `bottom-right` or `bottom-left`.

Changes are applied within about a second while the overlay is running.

Missing keys and invalid values fall back to their default settings.

## NVIDIA GPU Support

GameStat uses NVIDIA Management Library (NVML) to retrieve NVIDIA GPU telemetry.

GPU selection priority is NVIDIA first, then Intel integrated graphics fallback. If no supported GPU is detected, GPU telemetry is unavailable.

When Intel integrated graphics is selected, GameStat shows the GPU name and a status message. Intel GPU telemetry is not yet implemented.

Verify that the NVIDIA driver is working:

```bash
nvidia-smi
```

The backend can retrieve:

- GPU temperature
- GPU utilization
- VRAM statistics
- Memory controller utilization

On hybrid graphics systems, Vulkan device selection and NVIDIA PRIME offloading depend on the installed driver and application configuration.

If NVIDIA telemetry is unavailable, check the driver installation and NVML availability.

## Overlay

GameStat provides a compact monitoring interface designed for gaming environments.

Current interface characteristics:

- Automatically sized window based on displayed content.
- Movable overlay with adjustable window position.
- Fixed window dimensions after initialization.
- Color-coded hardware labels.
- Compact spacing and typography.
- Dark background.
- Live metric updates.
- Configurable metric visibility.
- Stale-data indication when telemetry stops updating.

### Compatibility

Overlay behavior depends on the desktop environment, window manager, compositor, graphics configuration, and game display mode.

X11 is the primary target for the current implementation.

Transparency, click-through behavior, always-on-top behavior, and exclusive fullscreen compatibility depend on the environment and require individual testing.

### Future Compatibility

GameStat is actively being developed to expand hardware and desktop environment support.

Intel integrated graphics detection is already supported. Broader GPU telemetry and additional vendor, desktop environment, and display system support will be introduced progressively as development and testing continue.

## Development Status

| Component | Status |
| ------------------------------- | ------------------------ |
| CPU monitoring | Implemented |
| RAM monitoring | Implemented |
| NVIDIA GPU monitoring | Implemented |
| VRAM monitoring | Implemented |
| GPU selection (NVIDIA priority, Intel fallback) | Implemented |
| Intel integrated graphics detection/status display | Implemented |
| Backend integration | Implemented |
| Backend crash detection and recovery | Implemented |
| C++ frontend | Implemented |
| Vulkan rendering | Implemented |
| Compact monitoring overlay | Implemented |
| Live metric display | Implemented |
| Movable overlay | Implemented |
| Frame capture module | Implemented |
| FPS monitoring | Implemented |
| FPS display in overlay | Implemented |
| In-game overlay display | Tested and working |
| Configuration management | Implemented |
| Metric visibility configuration | Implemented |
| Extended game compatibility | Requires further testing |
| Additional GPU telemetry and hardware support | Planned |
| Additional desktop environment support | Planned |

## Roadmap

- [x] CPU monitoring
- [x] RAM monitoring
- [x] NVIDIA GPU monitoring
- [x] VRAM monitoring
- [x] GPU selection with Intel integrated graphics fallback
- [x] Intel integrated graphics detection/status display
- [x] Python-to-C++ communication
- [x] Vulkan frontend
- [x] Compact overlay interface
- [x] Live metric rendering
- [x] FPS monitoring
- [x] FPS display in overlay
- [x] In-game overlay testing
- [x] Configuration management
- [x] Configurable metric visibility
- [x] Movable overlay
- [x] Advanced overlay customization
- [x] Backend crash detection and recovery
- [ ] Configurable window dimensions
- [ ] Extended game compatibility testing
- [ ] Additional GPU telemetry and hardware support
- [ ] Additional desktop environment support
- [ ] Installation packages for Linux distributions
- [ ] Expanded documentation

## Troubleshooting

**FPS shows `--` while a game is running**

- Make sure the game was launched with `gamestat` (or with the overlay running and `GAMESTAT_VULKAN_CAPTURE=1` set).
- Check that the capture package is installed in the backend environment:

  `back/.venv/bin/python -c "import gamestat_capture"`

- Check that the capture libraries can find each other:

  `ldd frame-capture/build/libgamestat_vulkan_layer.so | grep gamestat`

  If `libgamestat_event.so` points to a missing path, rebuild `frame-capture`.
- Test the layer outside the game with `GAMESTAT_VULKAN_CAPTURE=1 vkcube`.

**A configuration value has no effect**

Check the spelling. Invalid values (for example `fals`) fall back to the default.

## Contributing

Contributions, bug reports, and suggestions are welcome.

Whether you want to report a bug, improve compatibility, contribute code, or suggest a feature, your participation is appreciated.

Feel free to open an issue or submit a pull request.

## License

GameStat is licensed under the **GPL-3.0 License**.

See the [LICENSE](LICENSE) file for details.

---

<p align="center">
  Made for Linux gaming.
</p>