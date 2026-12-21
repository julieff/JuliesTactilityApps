---
name: tactility-sdk
description: How to write, build, install and debug apps with the Tactility SDK and its tt tool. Use this whenever work touches a Tactility app, even if the SDK isn't mentioned - adding or changing app code or UI, manifest.properties, tactility_component_register, tt commands, a failing build ("SDK ... not found"), choosing a header or module, or a device crash log with a Backtrace. Also use it before calling any app change done, because a successful build doesn't show that the app runs on the device.
---

# Tactility SDK

Apps are ELF files that the firmware loads at run time. That is why several mistakes get through the build and only show on the device. This skill covers the SDK itself. The app rules of a repository (`.claude/rules/`, such as TactilityApps') cover LVGL threading, memory, style and translations: follow them and don't restate them.

## Find the API in the installed SDK

Read the headers of the SDK that the build uses instead of relying on memory:

```
~/.tactility/sdk/<version>/platform-<platform>/TactilitySDK/
  Modules/<module>/include/            one folder per module
  Libraries/TactilityKernel/include/   tactility/*.h: devices, drivers, memory, preferences, concurrency
  Libraries/lvgl/include/
  TactilitySDK.cmake
```

`./tt sdk`, run where the app's manifest is found, prints the selected version.

An app gets only the kernel and `app-module` by default. Name every other module in `REQUIRES` of `tactility_component_register()`, using the folder name under `Modules/`:

| Need | Module | Headers |
|---|---|---|
| App lifecycle, events, paths, starting apps | `app-module` | `app/*.h` |
| LVGL widgets, fonts, theme, grid navigation | `lvgl-module` | `lvgl/*.h`, `lvgl/widgets/*.h` |
| Windows, dialogs, system bars | `lvgl-window-manager-module` | `lvgl_window_manager/*.h` |
| HTTP client, server, downloads | `http-module` | `http/*.h` |
| Encryption with the device key | `crypt-module` | `crypt/*.h` |
| Translations | `localisation-module` | `localisation/*.h` |

For anything else (Wi-Fi, Bluetooth, GPS, sound, notifications, JSON, zip, JPEG), list `Modules/`.

The HTTP server of the 0.9.0 SDK has no TLS setting. What an app serves can be read and changed on the way, so say so where users send secrets to it.

A new app starts from `tt app create`. `Apps/HelloWorld` in TactilityApps shows a minimal window and event loop.

## Build and install with tt

Source ESP-IDF first. The SDK refuses a version that differs from its `idf-version.txt`.

Run `tt` **from the app folder**, for example `cd Apps/Calendar && ../../tt app build`. From a repository root, `tt` prepares the SDK for the first app in alphabetical order before `-p` is applied, so a platform that only your app needs is never downloaded and the build reports `SDK ... for esp32 not found`.

| Command | Does |
|---|---|
| `tt app build` | Builds every platform of the manifest. `-a esp32s3` builds one. |
| `tt app bir -h <ip>` | Builds, installs and runs on a device |
| `tt app translations` | Writes `translations/messages.pot`. Delete it after use. |
| `tt app clean` | Removes the build folders |
| `tt host <ip>` | Stores the device, so `-h` can be left out |
| `tt update-sdk` | Replaces an SDK that was published again |

The SDK version is `sdk.version` of `tactility.properties` plus a channel: `-dev` on `main` and other branches, the newest beta on branch `beta`, none on `stable`. `TT_SDK_CHANNEL` overrides the branch, so check it when the version is unexpected.

Installing changes the user's device, so do it only when asked.

A newer channel can have headers that an older one lacks (`crypt/primitives.h` was in 0.9.0-dev but not in 0.9.0-beta.1). If the app publishes from another channel than you develop on, also build with that one, for example `TT_SDK_CHANNEL=beta`.

When `tt` or the SDK itself causes a problem, give the workaround and also suggest the fix in the tool, naming the file and function. A workaround leaves the next person to hit the same thing. Don't change the tool unasked.

## A successful build is not a working app

Check these before saying a UI or app change works. Each one built cleanly and then failed on a device or did not build for the simulator.

- **Toolbar:** at most `TOOLBAR_ACTION_LIMIT` (5) actions. A sixth halts the device with `max actions reached`. Count the actions that are created, including hidden ones. When the toolbar is full, make the smallest change that frees a slot, such as moving one button to the system bar's main action, and ask before removing a button or its function. If you can't ask, don't remove any, and say what you moved.
- **State not set yet:** `create_widgets` builds hidden panels too, and its update functions run before the user has chosen anything. A zero date or index there can abort. Return early while a panel is closed.
- **Stack:** the app's task has the size of `app.N.stack.depth`. Large structs and several locals in one function, plus everything below it, can overflow. Keep big objects in containers or on the heap. Vendored libraries are a common source: one QR decoder function used 8.9 KB. Tasks that a service starts for you, such as an HTTP server's, have their own stack size. Run `stack_frames.py`.
- **Exports:** the loader resolves only functions that the firmware exports, and ordinary C library functions can be missing (`rint` was). Run `check_exports.py`.
- **Warnings on one platform:** the `esp32` build stopped on `-Werror=format-truncation` in code that other builds had accepted. Build every platform of the manifest.
- **Clock:** `system_time_is_synced()` is false after a restart without network, even when the clock is still right. Don't hide what depends on the time for that reason alone.
- **Platform APIs:** ESP-only headers such as `esp_random.h` break the simulator (`linux-*`) build.

Host tests are useful for code without UI: compile the source files with `g++ -fsanitize=address,undefined` and stub headers. They say nothing about LVGL, the stack or the loader.

## Try it in the simulator

The simulator runs the `linux-x86_64` build headless, so a UI can be driven and looked at. Work on a copy, never on the user's simulator data:

1. Copy `~/.tactility/sdk/<version>/simulator-linux-x86_64/` to a temporary folder.
2. In the copy, set `enableOnBoot=true` in `data/tactility/service/development-server/server.properties`, and delete `server.crt` and `server.key` next to it, so the copy gets a certificate of its own.
3. Put `<SHA-256 hex of the client certificate, DER> <name>` in `trusted_clients.txt` next to it, which skips the approval on screen. Use a scratch `HOME` for the client, so it gets a certificate of its own.
4. Untar the `.app` into `data/tactility/app/<package id>/`.
5. Start it from the copy with `SDL_VIDEODRIVER=dummy ./Tactility`, then drive it with `drive_simulator.py`.

- Restart the simulator after reinstalling an app, or it can keep running the old library.
- Input sent right after an app starts can get lost. Take a screenshot after each step and check it before the next, and don't discard the script's error output.
- To test failed saves, make the app's folder under `data/tactility/appdata/` read-only.

It shows nothing about the ESP stack, the loader or real hardware such as a camera.

State what was run and what wasn't. "Builds for four platforms" and "works on the device" are different claims.

## Scripts

Except for `drive_simulator.py`, all need an existing build of the app (`tt app build`) and run from the repository root. They relink into a temporary folder and leave the build alone.

```sh
S=.claude/skills/tactility-sdk/scripts
python3 $S/check_exports.py Apps/<App> [--firmware ../Tactility]
python3 $S/stack_frames.py Apps/<App>
python3 $S/decode_backtrace.py Apps/<App> crash.log
HOME=<scratch> python3 $S/drive_simulator.py <sdk version> <simulator copy> run <app id> shot screen.png
```

`check_exports.py` needs a checkout of the Tactility firmware, because the SDK has no list of exports. The checkout must match the device's firmware to be conclusive: `platform-<platform>/commit` in the SDK folder names the revision the SDK was built from. Check against the revision of each channel the app is published for. `stack_frames.py` and `decode_backtrace.py` support esp32 and esp32s3 only.

## Debug a device crash

1. Get the log from the app start on. Decoding needs the `ELF: elf->entry=0x...` line, not only the backtrace.
2. Don't rebuild before decoding: the build folder must be the one that was installed.
3. Run `decode_backtrace.py`. Addresses marked `(firmware)` are outside the app.
4. A `Check failed: <message> at <file>:<line>` line names a firmware source file. Read it in the firmware checkout, it usually states the limit that the app broke.
5. `abort()` inside a standard library call often means an invalid argument or a failed allocation, since apps have no exceptions. Look at the first app frame below it.
