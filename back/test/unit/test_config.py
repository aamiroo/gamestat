import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "config"))

import config as display_config


def test_defaults_include_fps_history():
    assert display_config.DEFAULTS["fps-history"] is True


def test_load_config_default_when_missing(tmp_path, monkeypatch):
    config_file = tmp_path / "config"
    config_file.write_text("[display]\nfps=true\n")

    monkeypatch.setattr(display_config, "config_paths", lambda: [config_file])

    result = display_config.load_config()

    assert result["fps-history"] is True
    assert result["fps"] is True


def test_load_config_reads_fps_history_false(tmp_path, monkeypatch):
    config_file = tmp_path / "config"
    config_file.write_text("[display]\nfps-history=false\n")

    monkeypatch.setattr(display_config, "config_paths", lambda: [config_file])

    result = display_config.load_config()

    assert result["fps-history"] is False


def test_load_config_invalid_fps_history_falls_back_to_default(tmp_path, monkeypatch):
    config_file = tmp_path / "config"
    config_file.write_text("[display]\nfps-history=notabool\n")

    monkeypatch.setattr(display_config, "config_paths", lambda: [config_file])

    result = display_config.load_config()

    assert result["fps-history"] is True
