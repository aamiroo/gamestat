import psutil
import sys

def ram_info ():

    """Get RAM information.
        Returns:
            dict: RAM total, used, available (GB) and usage percentage.
            None: If an error occurs.
"""
    try:
        memory = psutil.virtual_memory()
    
        return{
            "total" : round(memory.total / (1024 ** 3), 2),
            "used" : round(memory.used / (1024 ** 3) , 2),
            "available" : round(memory.available / (1024 ** 3) , 2),
            "percent" : memory.percent
        }
    except (OSError , ValueError , RuntimeError) as error:
        print(f"[RAM INFORMATION ERROR] {error}", file=sys.stderr)
        return None

if __name__ == "__main__":
    ram = ram_info()

    print(f"RAM Total: {ram['total']} GB")
    print(f"RAM Used: {ram['used']} GB")
    print(f"RAM Available: {ram['available']} GB")
    print(f"RAM Usage: {ram['percent']} %")