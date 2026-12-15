#!/usr/bin/env python3
"""Lists functions that a built app calls but no Tactility module exports. The app would fail to load."""

import argparse
import os
import re
import sys

import app_elf

EXPORT = re.compile(r'DEFINE_[A-Z_]*SYMBOL[A-Z_]*\(\s*"?([A-Za-z_]\w*)"?|\{\s*"([A-Za-z_]\w*)"\s*,\s*\(void\s*\*\)|ESP_ELFSYM_EXPORT\(\s*(\w+)')


def exported_symbols(firmware):
    names = set()
    for root, directories, files in os.walk(firmware):
        directories[:] = [name for name in directories if not name.startswith("build") and name != ".git"]
        for name in files:
            if name.endswith((".c", ".cpp", ".h", ".inc")):
                with open(os.path.join(root, name), errors="replace") as file:
                    names.update(next(filter(None, match)) for match in EXPORT.findall(file.read()))
    return names


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", help="the app folder")
    parser.add_argument("--platform", default="esp32s3")
    parser.add_argument("--firmware", default="../Tactility", help="a checkout of the Tactility firmware")
    arguments = parser.parse_args()
    if not os.path.isdir(os.path.join(arguments.firmware, "Modules")):
        app_elf.fail(f"the SDK has no list of exports: pass --firmware with a Tactility checkout ({arguments.firmware} isn't one)")

    directory = app_elf.build_directory(arguments.app, arguments.platform)
    elf = app_elf.app_elf(directory)
    output = app_elf.run([app_elf.tool(directory, "nm"), "-D", "-u", elf])
    needed = {line.split()[-1] for line in output.splitlines() if line.strip() and line.split()[-2] != "w"}
    if not needed:
        app_elf.fail("found no undefined symbols, so nothing was checked")
    missing = sorted(needed - exported_symbols(arguments.firmware))
    print(f"{len(needed)} symbols needed, {len(missing)} not found in the exports of {arguments.firmware}")
    for name in missing:
        print(f"  {name}")
    sys.exit(1 if missing else 0)


if __name__ == "__main__":
    main()
