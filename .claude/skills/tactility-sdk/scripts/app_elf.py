# Shared helpers: find an app's build, its toolchain and a copy of its ELF that still has symbols.
import atexit
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile


def fail(message):
    sys.exit(f"error: {message}")


def build_directory(app, platform):
    directory = os.path.join(app, "build", f"cmake-build-{platform}")
    if not os.path.isfile(os.path.join(directory, "build.ninja")):
        fail(f"no build for {platform} in {directory}: run 'tt app build' first")
    return directory


def app_elf(directory):
    found = glob.glob(os.path.join(directory, "*.app.elf"))
    if len(found) != 1:
        fail(f"expected one *.app.elf in {directory}, found {len(found)}")
    return found[0]


def link_command(directory):
    """The linker call of build.ninja, without the strip step that follows it"""
    with open(os.path.join(directory, "build.ninja")) as file:
        for line in file:
            if line.lstrip().startswith("COMMAND = ") and ".app.elf" in line and "-elf-gcc " in line:
                parts = line.split("COMMAND = ", 1)[1].strip().split(" && ")
                return next(part for part in parts if "-elf-gcc " in part).split()
    fail(f"no link command for the app ELF in {directory}/build.ninja")


def tool(directory, name):
    """A binutils program of the toolchain that linked the app, e.g. "nm" """
    compiler = link_command(directory)[0]
    return re.sub(r"gcc$", name, compiler)


def run(command, **kwargs):
    result = subprocess.run(command, capture_output=True, text=True, **kwargs)
    if result.returncode != 0 and not result.stdout:
        fail(f"{os.path.basename(command[0])} failed: {result.stderr.strip()}")
    return result.stdout


def symbol_elf(directory):
    """Links the app again, unstripped, into a temporary file. The code has the same layout as the installed app."""
    command = [part for part in link_command(directory) if part not in ("-Wl,--strip-all", "-Wl,--strip-debug")]
    temporary = tempfile.mkdtemp(prefix="tactility-symbols-")
    atexit.register(shutil.rmtree, temporary, ignore_errors=True)
    output = os.path.join(temporary, "app.elf")
    command[command.index("-o") + 1] = output
    result = subprocess.run(command, cwd=directory, capture_output=True, text=True)
    if result.returncode != 0:
        fail(f"linking failed: {result.stderr.strip()}")
    return output


def entry_address(directory, elf):
    output = run([tool(directory, "readelf"), "-h", elf])
    return int(re.search(r"Entry point address:\s+(0x[0-9a-f]+)", output).group(1), 16)


def text_section(directory, elf):
    output = run([tool(directory, "readelf"), "-S", "-W", elf])
    match = re.search(r"\.text\s+PROGBITS\s+([0-9a-f]+)\s+[0-9a-f]+\s+([0-9a-f]+)", output)
    start = int(match.group(1), 16)
    return start, start + int(match.group(2), 16)
