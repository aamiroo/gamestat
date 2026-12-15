import cpu
import ram
import gpu
import fps
import advance_gpu

import json
import time

import sys
from pathlib import Path

# System information collector module
# Gathers CPU, RAM, and GPU metrics from the system and returns them as a JSON object.


sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "config"))
import config as display_config

def get_gpu_metrics(gpu_selection):
    """
    Collect metrics from the selected GPU provider.

    NVIDIA metrics are collected through the existing gpu.py module.
    Intel metrics are not implemented yet.
    """

    empty_metrics = {
        "temp": None,
        "usage": None,
        "vram": None,
        "memory_usage": None,
        "clock": None,
        "power": None,
    }

    if gpu_selection is None:
        return {
            "provider": None,
            "name": None,
            "available": False,
            **empty_metrics,
        }

    if gpu_selection.provider == "nvidia":
        handle = gpu_selection.handle

        return {
            "provider": "nvidia",
            "name": gpu_selection.name,
            "available": True,
            "temp": gpu.gpu_temp(handle),
            "usage": gpu.gpu_usage(handle),
            "vram": gpu.vram_info(handle),
            "memory_usage": gpu.gpu_memory_usage(handle),
            "clock": gpu.gpu_clock(handle),
            "power": gpu.gpu_power(handle),
        }

    if gpu_selection.provider == "intel":
        return {
            "provider": "intel",
            "name": gpu_selection.name,
            "available": True,
            **empty_metrics,
        }

    return {
        "provider": None,
        "name": None,
        "available": False,
        **empty_metrics,
    }
def sys_info(gpu_selection):
    

    return{

            "cpu": {
                "temp": cpu.cpu_temp(),
                "usage": cpu.cpu_usage()
            },
            "ram": ram.ram_info(),
            "gpu": get_gpu_metrics(gpu_selection),
            "fps" :fps.fps_info(),
            "config" : display_config.load_config(),
    }
    

if __name__ == "__main__":

    gpu_selection= None
    
    try:
        gpu_selection= advance_gpu.select_gpu()
        
        cpu.cpu_usage()  # prime CPU usage baseline
        while True:
            time.sleep(1)

            info = sys_info(gpu_selection)

            print(json.dumps(info, indent=4))
    finally:
        advance_gpu.shutdown_gpu(gpu_selection)