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
| Translations | `localisation-module` | `localisation/*.h` |

For anything else (Wi-Fi, Bluetooth, GPS, sound, notifications, JSON, zip, JPEG, crypto), list `Modules/`.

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

When `tt` or the SDK itself causes a problem, give the workaround and also suggest the fix in the tool, naming the file and function. A workaround leaves the next person to hit the same thing. Don't change the tool unasked.

## A successful build is not a working app

Check these before saying a UI or app change works. Each one built cleanly and then failed on a device or did not build for the simulator.

- **Toolbar:** at most `TOOLBAR_ACTION_LIMIT` (5) actions. A sixth halts the device with `max actions reached`. Count the actions that are created, including hidden ones. When the toolbar is full, make the smallest change that frees a slot, such as moving one button to the system bar's main action, and ask before removing a button or its function. If you can't ask, don't remove any, and say what you moved.
- **State not set yet:** `create_widgets` builds hidden panels too, and its update functions run before the user has chosen anything. A zero date or index there can abort. Return early while a panel is closed.
- **Stack:** the app's task has the size of `app.N.stack.depth`. Large structs and several locals in one function, plus everything below it, can overflow. Keep big objects in containers or on the heap. Run `stack_frames.py`.
- **Exports:** the loader resolves only functions that the firmware exports. Run `check_exports.py`.
- **Platform APIs:** ESP-only headers such as `esp_random.h` break the simulator (`linux-*`) build.

Host tests are useful for code without UI: compile the source files with `g++ -fsanitize=address,undefined` and stub headers. They say nothing about LVGL, the stack or the loader.

State what was run and what wasn't. "Builds for four platforms" and "works on the device" are different claims.

## Scripts

All need an existing build of the app (`tt app build`) and run from the repository root. They relink into a temporary folder and leave the build alone.

```sh
S=.claude/skills/tactility-sdk/scripts
python3 $S/check_exports.py Apps/<App> [--firmware ../Tactility]
python3 $S/stack_frames.py Apps/<App>
python3 $S/decode_backtrace.py Apps/<App> crash.log
```

`check_exports.py` needs a checkout of the Tactility firmware, because the SDK has no list of exports. The checkout must match the device's firmware to be conclusive. The other two support esp32 and esp32s3 only.

## Debug a device crash

1. Get the log from the app start on. Decoding needs the `ELF: elf->entry=0x...` line, not only the backtrace.
2. Don't rebuild before decoding: the build folder must be the one that was installed.
3. Run `decode_backtrace.py`. Addresses marked `(firmware)` are outside the app.
4. A `Check failed: <message> at <file>:<line>` line names a firmware source file. Read it in the firmware checkout, it usually states the limit that the app broke.
5. `abort()` inside a standard library call often means an invalid argument or a failed allocation, since apps have no exceptions. Look at the first app frame below it.
