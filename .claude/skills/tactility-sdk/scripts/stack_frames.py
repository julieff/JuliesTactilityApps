#!/usr/bin/env python3
"""Lists the functions of a built app with the largest stack frames (ESP32 and ESP32-S3)."""

import argparse
import re

import app_elf


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", help="the app folder")
    parser.add_argument("--platform", default="esp32s3")
    parser.add_argument("--minimum", type=int, default=500, help="smallest frame to list, in bytes")
    arguments = parser.parse_args()
    if arguments.platform not in ("esp32", "esp32s3"):
        app_elf.fail("only the Xtensa platforms esp32 and esp32s3 are supported")

    directory = app_elf.build_directory(arguments.app, arguments.platform)
    symbols = app_elf.symbol_elf(directory)
    output = app_elf.run([app_elf.tool(directory, "objdump"), "-d", "-C", symbols])
    frames = []
    name = None
    for line in output.splitlines():
        label = re.match(r"^[0-9a-f]+ <(.*)>:$", line)
        if label:
            name = label.group(1)
            continue
        # The first instruction of a function reserves its frame
        entry = re.search(r"\bentry\s+a1, (\S+)", line)
        if entry and name:
            frames.append((int(entry.group(1), 0), name))
            name = None
    if not frames:
        app_elf.fail("found no functions")
    for size, function in sorted(frames, reverse=True):
        if size >= arguments.minimum:
            print(f"{size:6}  {function[:150]}")
    print(f"{len(frames)} functions checked. Frames of a call chain add up.")


if __name__ == "__main__":
    main()
