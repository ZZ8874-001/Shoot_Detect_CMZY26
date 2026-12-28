"""Check ELF load addresses and DMA placement, including the .data Flash image."""
from pathlib import Path
import argparse
import re
import shutil
import subprocess

FLASH_BEGIN = 0x08000000
SETTINGS_BEGIN = 0x0801C000
RAM_BEGIN = 0x20000000
RAM_END = 0x2000C000


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("elf", type=Path)
    args = parser.parse_args()
    tool = shutil.which("arm-none-eabi-objdump")
    if not tool:
        raise SystemExit("arm-none-eabi-objdump is required")
    output = subprocess.check_output([tool, "-h", str(args.elf)], text=True)
    rows = output.splitlines()
    flash_end = FLASH_BEGIN
    ram_end = RAM_BEGIN
    dma = None
    for index, row in enumerate(rows):
        match = re.match(r"\s*\d+\s+(\S+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)", row)
        if not match:
            continue
        name, size, address, load = match.groups()
        size, address, load = (int(value, 16) for value in (size, address, load))
        flags = rows[index + 1] if index + 1 < len(rows) else ""
        if size and "ALLOC" in flags and "LOAD" in flags:
            if not FLASH_BEGIN <= load < SETTINGS_BEGIN or load + size > SETTINGS_BEGIN:
                raise SystemExit(f"FAIL: {name} load image 0x{load:08X}+0x{size:X} escapes application Flash")
            flash_end = max(flash_end, load + size)
        if size and "ALLOC" in flags and RAM_BEGIN <= address < RAM_END:
            ram_end = max(ram_end, address + size)
            if ram_end > RAM_END:
                raise SystemExit(f"FAIL: {name} exceeds SRAM1")
        if name == ".adc_dma":
            dma = (address, size)
    if dma is None or dma[1] != 16384 or not RAM_BEGIN <= dma[0] <= RAM_END - dma[1]:
        raise SystemExit("FAIL: ADC ring must occupy exactly 16 KiB in SRAM1")
    print(f"PASS: image end 0x{flash_end:08X} < 0x{SETTINGS_BEGIN:08X}; "
          f"DMA 0x{dma[0]:08X}+{dma[1]}; SRAM1 reserved through 0x{ram_end:08X}; "
          f"free {RAM_END - ram_end} bytes")


if __name__ == "__main__":
    main()
