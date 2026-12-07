
import pytest
from unittest.mock import patch

import cpu


# CPU TEMP TESTS

def test_cpu_temp_returns_package_temperature(tmp_path, monkeypatch):

    hwmon = tmp_path / "hwmon0"
    hwmon.mkdir()

    (hwmon / "name").write_text("coretemp")
    (hwmon / "temp1_label").write_text("Package id 0")
    (hwmon / "temp1_input").write_text("45000")

    monkeypatch.setattr(cpu, "Path", lambda _: tmp_path)

    result = cpu.cpu_temp()

    assert result == 45.0


def test_cpu_temp_returns_none_when_coretemp_not_found(tmp_path, monkeypatch):

    hwmon = tmp_path / "hwmon0"
    hwmon.mkdir()

    (hwmon / "name").write_text("acpitz")

    monkeypatch.setattr(cpu, "Path", lambda _: tmp_path)

    result = cpu.cpu_temp()

    assert result is None


def test_cpu_temp_returns_none_when_package_label_not_found(tmp_path, monkeypatch):
    
    hwmon = tmp_path / "hwmon0"
    hwmon.mkdir()

    (hwmon / "name").write_text("coretemp")
    (hwmon / "temp1_label").write_text("Core 0")

    monkeypatch.setattr(cpu, "Path", lambda _: tmp_path)

    result = cpu.cpu_temp()

    assert result is None


def test_cpu_temp_returns_none_when_input_file_missing(tmp_path, monkeypatch):

    hwmon = tmp_path / "hwmon0"
    hwmon.mkdir()

    (hwmon / "name").write_text("coretemp")
    (hwmon / "temp1_label").write_text("Package id 0")

    monkeypatch.setattr(cpu, "Path", lambda _: tmp_path)

    result = cpu.cpu_temp()

    assert result is None


def test_cpu_temp_returns_none_when_temperature_is_invalid(tmp_path, monkeypatch):

    hwmon = tmp_path / "hwmon0"
    hwmon.mkdir()

    (hwmon / "name").write_text("coretemp")
    (hwmon / "temp1_label").write_text("Package id 0")
    (hwmon / "temp1_input").write_text("invalid")

    monkeypatch.setattr(cpu, "Path", lambda _: tmp_path)

    result = cpu.cpu_temp()

    assert result is None


# CPU USAGE TESTS

def test_cpu_usage_returns_valid_value():

    expected = 45.5

    with patch("cpu.psutil.cpu_percent", return_value=expected):
        result = cpu.cpu_usage()

    assert result == expected


def test_cpu_usage_returns_none_on_os_error():
   
    with patch("cpu.psutil.cpu_percent", side_effect=OSError):
        result = cpu.cpu_usage()

    assert result is None


def test_cpu_usage_returns_none_on_value_error():
    
    with patch("cpu.psutil.cpu_percent", side_effect=ValueError):
        result = cpu.cpu_usage()

    assert result is None
