
import os
import tempfile

from pathlib import Path
from unittest.mock import patch, Mock

import pynvml

from advance_gpu import (
    GPUSelection,
    get_drm_devices_path,
    detect_integrated_gpu,
    select_nvidia_gpu,
    select_gpu,
    shutdown_gpu
)


def test_get_drm_devices_path_default():
    with patch.dict(os.environ, {}, clear=True):
        result = get_drm_devices_path()

    assert result == Path("/sys/class/drm")


def test_get_drm_devices_path_custom():
    custom_path = "/tmp/test-drm"

    with patch.dict(
        os.environ,
        {"GAMESTAT_DRM_PATH": custom_path}
    ):
        result = get_drm_devices_path()

    assert result == Path(custom_path)


def test_detect_integrated_gpu_success():
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)

        device = root / "pci-device"
        device.mkdir()

        (device / "vendor").write_text("0x8086")
        (device / "device").write_text("0x46a3")
        (device / "class").write_text("0x030000")

        card = root / "card0"
        card.mkdir()
        (card / "device").symlink_to(device)

        with patch.dict(
            os.environ,
            {"GAMESTAT_DRM_PATH": temp}
        ):
            result = detect_integrated_gpu()

    assert result is not None
    assert result.provider == "intel"
    assert result.name == "Intel Graphics (0x46a3)"
    assert result.device_path == device.resolve()
    assert result.handle is None
    assert result.nvml_initialized is False


def test_detect_integrated_gpu_ignores_non_intel():
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)

        device = root / "pci-device"
        device.mkdir()

        (device / "vendor").write_text("0x10de")
        (device / "device").write_text("0x1f91")
        (device / "class").write_text("0x030000")

        card = root / "card0"
        card.mkdir()
        (card / "device").symlink_to(device)

        with patch.dict(
            os.environ,
            {"GAMESTAT_DRM_PATH": temp}
        ):
            result = detect_integrated_gpu()

    assert result is None


def test_detect_integrated_gpu_ignores_non_display_device():
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)

        device = root / "pci-device"
        device.mkdir()

        (device / "vendor").write_text("0x8086")
        (device / "device").write_text("0x1234")
        (device / "class").write_text("0x060000")

        card = root / "card0"
        card.mkdir()
        (card / "device").symlink_to(device)

        with patch.dict(
            os.environ,
            {"GAMESTAT_DRM_PATH": temp}
        ):
            result = detect_integrated_gpu()

    assert result is None


def test_detect_integrated_gpu_not_found():
    with tempfile.TemporaryDirectory() as temp:
        with patch.dict(
            os.environ,
            {"GAMESTAT_DRM_PATH": temp}
        ):
            result = detect_integrated_gpu()

    assert result is None


@patch("advance_gpu.nvidia_gpu.init_gpu")
def test_select_nvidia_gpu_unavailable(mock_init):
    mock_init.return_value = None

    result = select_nvidia_gpu()

    mock_init.assert_called_once_with()
    assert result is None


@patch("advance_gpu.pynvml.nvmlDeviceGetName")
@patch("advance_gpu.nvidia_gpu.init_gpu")
def test_select_nvidia_gpu_success(mock_init, mock_get_name):
    handle = Mock()

    mock_init.return_value = handle
    mock_get_name.return_value = "NVIDIA GeForce GTX 1650"

    result = select_nvidia_gpu()

    mock_init.assert_called_once_with()
    mock_get_name.assert_called_once_with(handle)

    assert result is not None
    assert result.provider == "nvidia"
    assert result.name == "NVIDIA GeForce GTX 1650"
    assert result.handle == handle
    assert result.nvml_initialized is True


@patch("advance_gpu.pynvml.nvmlDeviceGetName")
@patch("advance_gpu.nvidia_gpu.init_gpu")
def test_select_nvidia_gpu_decodes_name(mock_init, mock_get_name):
    handle = Mock()

    mock_init.return_value = handle
    mock_get_name.return_value = b"NVIDIA Test GPU"

    result = select_nvidia_gpu()

    assert result.name == "NVIDIA Test GPU"


@patch("advance_gpu.pynvml.nvmlShutdown")
@patch("advance_gpu.pynvml.nvmlDeviceGetName")
@patch("advance_gpu.nvidia_gpu.init_gpu")
def test_select_nvidia_gpu_name_error(
    mock_init,
    mock_get_name,
    mock_shutdown
):
    handle = Mock()

    mock_init.return_value = handle
    mock_get_name.side_effect = pynvml.NVMLError(1)

    result = select_nvidia_gpu()

    assert result is None
    mock_shutdown.assert_called_once_with()


def test_select_gpu_prefers_nvidia():
    fake_nvidia = GPUSelection(
        provider="nvidia",
        name="NVIDIA Test GPU",
        handle=Mock(),
        nvml_initialized=True
    )

    with patch(
        "advance_gpu.select_nvidia_gpu",
        return_value=fake_nvidia
    ) as mock_nvidia, patch(
        "advance_gpu.detect_integrated_gpu"
    ) as mock_intel:

        result = select_gpu()

    mock_nvidia.assert_called_once_with()
    mock_intel.assert_not_called()

    assert result == fake_nvidia
    assert result.provider == "nvidia"


def test_select_gpu_fallback_to_intel():
    fake_intel = GPUSelection(
        provider="intel",
        name="Intel Graphics (0x46a3)",
        device_path=Path("/tmp/intel-test")
    )

    with patch(
        "advance_gpu.select_nvidia_gpu",
        return_value=None
    ) as mock_nvidia, patch(
        "advance_gpu.detect_integrated_gpu",
        return_value=fake_intel
    ) as mock_intel:

        result = select_gpu()

    mock_nvidia.assert_called_once_with()
    mock_intel.assert_called_once_with()

    assert result == fake_intel
    assert result.provider == "intel"


def test_select_gpu_no_supported_gpu():
    with patch(
        "advance_gpu.select_nvidia_gpu",
        return_value=None
    ), patch(
        "advance_gpu.detect_integrated_gpu",
        return_value=None
    ):

        result = select_gpu()

    assert result is None


@patch("advance_gpu.pynvml.nvmlShutdown")
def test_shutdown_gpu_nvidia(mock_shutdown):
    selection = GPUSelection(
        provider="nvidia",
        name="NVIDIA Test GPU",
        handle=Mock(),
        nvml_initialized=True
    )

    shutdown_gpu(selection)

    mock_shutdown.assert_called_once_with()


@patch("advance_gpu.pynvml.nvmlShutdown")
def test_shutdown_gpu_intel(mock_shutdown):
    selection = GPUSelection(
        provider="intel",
        name="Intel Test GPU",
        device_path=Path("/tmp/intel-test")
    )

    shutdown_gpu(selection)

    mock_shutdown.assert_not_called()


@patch("advance_gpu.pynvml.nvmlShutdown")
def test_shutdown_gpu_uninitialized_nvidia(mock_shutdown):
    selection = GPUSelection(
        provider="nvidia",
        name="NVIDIA Test GPU",
        handle=Mock(),
        nvml_initialized=False
    )

    shutdown_gpu(selection)

    mock_shutdown.assert_not_called()


@patch("advance_gpu.pynvml.nvmlShutdown")
def test_shutdown_gpu_none(mock_shutdown):
    shutdown_gpu(None)

    mock_shutdown.assert_not_called()
