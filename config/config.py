import configparser
import json
import os
from pathlib import Path

DEFAULTS = {
    "cpu-temp": True,
    "cpu-use": True,
    "ram-use": True,
    "gpu-temp": True,
    "gpu-use": True,
    "gpu-power": True,
    "gpu-clock": True,
    "gpu-mem-ctrl": True,
    "vram": True,
    "fps": True,
    "fps-history": True,
}

POSITIONS = ("top-left", "top-right", "bottom-right", "bottom-left")
DEFAULT_POSITION = "top-left"

# Config file locations, first existing one wins:
#   1. the user config:  $XDG_CONFIG_HOME/gamestat/config  (default ~/.config/gamestat/config)
#   2. the project config next to this file (config/config)
# With neither, the defaults above are used.
CONFIG_PATH = Path(__file__).parent / "config"


def config_paths():
    base = os.environ.get("XDG_CONFIG_HOME") or str(Path.home() / ".config")
    return [Path(base) / "gamestat" / "config", CONFIG_PATH]


def load_config():
    config = configparser.ConfigParser()

    config.read_dict({
        "display": {
            key: str(value).lower()
            for key, value in DEFAULTS.items()
        }
    })
    try:
        for path in config_paths():
            if path.is_file():
                config.read(path)
                break
    except (OSError, configparser.Error):
        pass

    result = {}

    for key, default in DEFAULTS.items():
        try:
            result[key] = config.getboolean("display", key, fallback=default)
        except ValueError:
            result[key] = default

    position = config.get("display", "position", fallback=DEFAULT_POSITION).strip().lower()
    result["position"] = position if position in POSITIONS else DEFAULT_POSITION
    return result


if __name__ == "__main__":
    # The C++ overlay runs this file at startup and reads the JSON it prints.
    print(json.dumps(load_config()))
