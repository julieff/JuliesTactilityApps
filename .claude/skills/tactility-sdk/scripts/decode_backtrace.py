#!/usr/bin/env python3
"""Turns the app addresses of a device crash log into functions and source lines (ESP32 and ESP32-S3)."""

import argparse
import re
import sys

import app_elf


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", help="the app folder, e.g. Apps/Calendar")
    parser.add_argument("log", help="a file with the boot log of the app start and the backtrace, or - for stdin")
    parser.add_argument("--platform", help="default: taken from the log")
    arguments = parser.parse_args()
    log = sys.stdin.read() if arguments.log == "-" else open(arguments.log, errors="replace").read()

    platform = arguments.platform
    if platform is None:
        match = re.search(r"/bin/(esp32[a-z0-9]*)/", log)
        platform = match.group(1) if match else app_elf.fail("the log names no platform: pass --platform")
    if platform not in ("esp32", "esp32s3"):
        app_elf.fail(f"{platform} is RISC-V, which this script doesn't decode")
    entry = re.findall(r"elf->entry=(0x[0-9a-fA-F]+)", log)
    if not entry:
        app_elf.fail("the log has no 'ELF: elf->entry=' line. It is printed when the app starts, before the crash")
    backtrace = re.findall(r"Backtrace:(.*)", log)
    if not backtrace:
        app_elf.fail("the log has no 'Backtrace:' line")

    directory = app_elf.build_directory(arguments.app, platform)
    installed = app_elf.app_elf(directory)
    bias = int(entry[-1], 16) - app_elf.entry_address(directory, installed)
    symbols = app_elf.symbol_elf(directory)
    start, end = app_elf.text_section(directory, symbols)
    if app_elf.text_section(directory, installed) != (start, end):
        app_elf.fail("the relinked code differs from the built app")

    for text in re.findall(r"(0x4[0-9a-fA-F]{7}):0x", backtrace[-1]):
        # ESP-IDF prints each address already moved back onto the call instruction (esp_cpu_process_stack_pc)
        address = int(text, 16) - bias
        if start <= address < end:
            where = app_elf.run([app_elf.tool(directory, "addr2line"), "-pfiaC", "-e", symbols, hex(address)])
            print(f"{text}  {where.strip().split(': ', 1)[1]}")
        else:
            print(f"{text}  (firmware)")
    print("\nOnly valid when the build folder is the one that was installed on the device.")


if __name__ == "__main__":
    main()
