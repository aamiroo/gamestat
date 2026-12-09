
from unittest.mock import patch, Mock

import pynvml

from gpu import (
    init_gpu,
    gpu_temp,
    gpu_usage,
    vram_info,
    gpu_memory_usage,
    gpu_clock,
    gpu_power
)


@patch("gpu.pynvml.nvmlDeviceGetHandleByIndex")
@patch("gpu.pynvml.nvmlInit")
def test_init_gpu_success(mock_init, mock_get_handle):
    handle = Mock()
    mock_get_handle.return_value = handle

    result = init_gpu()

    mock_init.assert_called_once_with()
    mock_get_handle.assert_called_once_with(0)
    assert result == handle


@patch("gpu.pynvml.nvmlInit")
def test_init_gpu_error(mock_init):
    mock_init.side_effect = pynvml.NVMLError(1)

    assert init_gpu() is None


@patch("gpu.pynvml.nvmlDeviceGetTemperature")
def test_gpu_temp_success(mock_get_temp):
    handle = Mock()
    mock_get_temp.return_value = 45

    result = gpu_temp(handle)

    assert result == 45
    mock_get_temp.assert_called_once_with(
        handle,
        pynvml.NVML_TEMPERATURE_GPU
    )


@patch("gpu.pynvml.nvmlDeviceGetTemperature")
def test_gpu_temp_error(mock_get_temp):
    mock_get_temp.side_effect = pynvml.NVMLError(1)

    assert gpu_temp(Mock()) is None


@patch("gpu.pynvml.nvmlDeviceGetUtilizationRates")
def test_gpu_usage_success(mock_get_utilization):
    mock_get_utilization.return_value = Mock(gpu=75)

    assert gpu_usage(Mock()) == 75


@patch("gpu.pynvml.nvmlDeviceGetUtilizationRates")
def test_gpu_usage_error(mock_get_utilization):
    mock_get_utilization.side_effect = pynvml.NVMLError(1)

    assert gpu_usage(Mock()) is None


@patch("gpu.pynvml.nvmlDeviceGetMemoryInfo")
def test_vram_info_success(mock_get_memory):
    mock_get_memory.return_value = Mock(
        total=4 * (1024 ** 3),
        used=2 * (1024 ** 3),
        free=2 * (1024 ** 3)
    )

    assert vram_info(Mock()) == {
        "total": 4.0,
        "used": 2.0,
        "free": 2.0,
        "percent": 50.0
    }


@patch("gpu.pynvml.nvmlDeviceGetMemoryInfo")
def test_vram_info_error(mock_get_memory):
    mock_get_memory.side_effect = pynvml.NVMLError(1)

    assert vram_info(Mock()) is None


@patch("gpu.pynvml.nvmlDeviceGetUtilizationRates")
def test_gpu_memory_usage_success(mock_get_utilization):
    mock_get_utilization.return_value = Mock(memory=60)

    assert gpu_memory_usage(Mock()) == 60


@patch("gpu.pynvml.nvmlDeviceGetUtilizationRates")
def test_gpu_memory_usage_error(mock_get_utilization):
    mock_get_utilization.side_effect = pynvml.NVMLError(1)

    assert gpu_memory_usage(Mock()) is None


@patch("gpu.pynvml.nvmlDeviceGetClockInfo")
def test_gpu_clock_success(mock_get_clock):
    handle = Mock()
    mock_get_clock.return_value = 1800

    result = gpu_clock(handle)

    assert result == 1800
    mock_get_clock.assert_called_once_with(
        handle,
        pynvml.NVML_CLOCK_GRAPHICS
    )


@patch("gpu.pynvml.nvmlDeviceGetClockInfo")
def test_gpu_clock_error(mock_get_clock):
    mock_get_clock.side_effect = pynvml.NVMLError(1)

    assert gpu_clock(Mock()) is None


@patch("gpu.pynvml.nvmlDeviceGetPowerUsage")
def test_gpu_power_success(mock_get_power):
    mock_get_power.return_value = 65000

    assert gpu_power(Mock()) == 65.0


@patch("gpu.pynvml.nvmlDeviceGetPowerUsage")
def test_gpu_power_error(mock_get_power):
    mock_get_power.side_effect = pynvml.NVMLError(1)

    assert gpu_power(Mock()) is None
