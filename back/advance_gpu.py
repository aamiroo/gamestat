
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import pynvml

import gpu as nvidia_gpu


@dataclass(frozen=True)
class GPUSelection:
    provider: str
    name: str
    handle: Any = None
    device_path: Path | None = None
    nvml_initialized: bool = False


def get_drm_devices_path() -> Path:
    """
    Return the DRM devices directory.

    The default Linux sysfs location can be overridden through
    the GAMESTAT_DRM_PATH environment variable.
    """
    
    configured_path = __import__("os").environ.get("GAMESTAT_DRM_PATH")

    if configured_path:
        return Path(configured_path).expanduser()

    return Path("/sys/class/drm")


def detect_integrated_gpu() -> GPUSelection | None:
    """
    Detect an Intel graphics device through Linux DRM sysfs.

    This function identifies Intel display devices. On the current
    target laptop, this corresponds to the integrated Intel GPU.
    """

    drm_path = get_drm_devices_path()

    if not drm_path.is_dir():
        print(
            f"[GPU DETECTION ERROR] DRM directory not found: {drm_path}",
            file=sys.stderr,
        )
        return None

    for device_link in sorted(drm_path.glob("card*/device")):
        try:
            device_path = device_link.resolve(strict=True)

            vendor_path = device_path / "vendor"
            device_id_path = device_path / "device"
            class_path = device_path / "class"

            if not all(
                path.is_file()
                for path in (vendor_path, device_id_path, class_path)
            ):
                continue

            vendor = vendor_path.read_text().strip().lower()
            device_id = device_id_path.read_text().strip().lower()
            device_class = class_path.read_text().strip().lower()

            if vendor != "0x8086":
                continue

            if not device_class.startswith("0x03"):
                continue

            return GPUSelection(
                provider="intel",
                name=f"Intel Graphics ({device_id})",
                device_path=device_path,
            )

        except (OSError, RuntimeError, ValueError) as error:
            print(
                f"[GPU DETECTION WARNING] "
                f"Could not inspect {device_link}: {error}",
                file=sys.stderr,
            )
            continue

    return None


def select_nvidia_gpu() -> GPUSelection | None:
    """
    Initialize NVIDIA through the existing gpu.py module.

    Metric collection remains the responsibility of gpu.py.
    """

    handle = nvidia_gpu.init_gpu()

    if handle is None:
        return None

    try:
        name = pynvml.nvmlDeviceGetName(handle)

        if isinstance(name, bytes):
            name = name.decode("utf-8", errors="replace")

        return GPUSelection(
            provider="nvidia",
            name=name,
            handle=handle,
            nvml_initialized=True,
        )

    except pynvml.NVMLError as error:
        print(
            f"[GPU INIT ERROR] NVIDIA device could not be inspected: {error}",
            file=sys.stderr,
        )

        # NVML initialization may have succeeded even though
        # retrieving the device information failed.
        try:
            pynvml.nvmlShutdown()
        except pynvml.NVMLError:
            pass

        return None


def select_gpu() -> GPUSelection | None:
    """
    Select the preferred available GPU.

    Priority:
        1. NVIDIA
        2. Intel graphics fallback
    """

    nvidia = select_nvidia_gpu()

    if nvidia is not None:
        print(f"[GPU] Selected NVIDIA: {nvidia.name}")
        return nvidia

    print(
        "[GPU] NVIDIA unavailable. Trying Intel fallback.",
        file=sys.stderr,
    )

    intel = detect_integrated_gpu()

    if intel is not None:
        print(f"[GPU] Selected Intel: {intel.name}")
        return intel

    print(
        "[GPU INIT ERROR] No supported GPU was detected.",
        file=sys.stderr,
    )

    return None


def shutdown_gpu(selection: GPUSelection | None) -> None:
    """
    Release NVIDIA resources when NVIDIA was initialized.
    """

    if selection is None:
        return

    if selection.provider != "nvidia":
        return

    if not selection.nvml_initialized:
        return

    try:
        pynvml.nvmlShutdown()
    except pynvml.NVMLError as error:
        print(
            f"[GPU SHUTDOWN WARNING] {error}",
            file=sys.stderr,
        )
