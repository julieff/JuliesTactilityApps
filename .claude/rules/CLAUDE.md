# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this repository is

These are personal apps for the [Tactility](https://github.com/TactilityProject) ESP32 OS, published as an app-hub catalog on S3 storage (`https://apps.s3.julieff7.ynh.fr/apps`). Each folder in `Apps/` is an independent app project. Keep every change inside the one app or utility module it concerns.

For architecture guidelines, the [Tactility App-Development documentation](https://github.com/TactilityProject/TactilityDocs/tree/main/docs/main/app-development) is the source of truth, even when you are changing existing local code.

## Environment setup

ESP targets need the ESP-IDF toolchain. **Never** compile or run ESP-IDF code without first sourcing its environment in the same shell as the build:

1. Set `IDF_PATH` to the ESP-IDF installation directory.
2. Activate the environment before any build command:
   - Bash/Zsh: `source "$IDF_PATH/export.sh"`
   - Windows PowerShell: `. "$env:IDF_PATH\export.ps1"`

Simulator builds use their matching host toolchain instead. On Windows, build Linux simulator targets in WSL. Native Linux hosts can use their own Linux toolchain. Cross-compiling `linux-aarch64` may require a container engine (ARM emulation).

## Build commands (`tt`)

`./tt` (Linux/macOS) and `tt.ps1` (Windows) wrap `tt.py`. It downloads the SDK and its tools into `~/.tactility/sdk/<version>/` and then runs `<command>.py` from that SDK's `tools/` directory. `tt app ...` is the SDK's `app.py`.

```sh
./tt app build --path Apps/MusicPlayer --architecture esp32s3   # one platform
cd Apps/MusicPlayer && ../../tt app build --path .              # all platforms in its target.platforms that this host can build (run from the app: from the root, tt reads the first Apps/*/manifest.properties)
./tt app clean --path Apps/MusicPlayer
./tt host <device-ip>                                           # store the device host for run/install
./tt app bir --path Apps/MusicPlayer -a esp32s3                 # build, install, run on the device
./tt app                                                        # help for all actions
```

On Windows PowerShell, always pass an explicit ESP architecture, for example `python tt.py app build --path Apps\SlovakiaTransit --architecture esp32s3`. Some SDK tool builds call `os.uname()` when checking simulator targets, and that fails on Windows. Avoid an all-platform build there unless you have verified that the installed tool supports it.

Build output goes to `Apps/<App>/build/` (`cmake-build-<platform>/`, plus the `.app` package).

**SDK version selection:** `tt.py` takes the SDK version from the project's manifest. At the repository root it uses the first `Apps/*/manifest.properties` it finds. Without a manifest, it uses the locally cached choice. If a manifest has no `target.sdk`, its SDK comes from `sdk.version` in the root `tactility.properties` (currently `0.12.0`) plus a suffix chosen by the git branch:

- `-dev` on `main` and other branches
- the newest beta on `beta`
- no suffix on `stable`

`TT_SDK_CHANNEL=develop|beta|stable` overrides the branch. `TACTILITY_SDK_PATH`, when set for `tt`, must point to an SDK release root that contains `sdk/<version>/`, not directly to a platform SDK directory.

A version label, especially a `-dev` one, does not guarantee that a particular API is present. Check the actual SDK headers and the exports of the matching firmware.

## Tests

There is no test framework. Each `Apps/<App>/tests/*.cpp` file is a standalone host program that uses `assert`; an abort means a failure. Some apps have a `tests/run.sh` that builds and runs all of them with the address and undefined behaviour sanitizers (`Apps/Auth`); otherwise compile each with `g++` by hand. Each app's README says how. For example, from `Apps/SMS`:

```sh
g++ -std=c++17 -I a7682e-module/include -I a7682e-module/main/Source tests/HistoryTests.cpp -o /tmp/t && /tmp/t
```

MusicPlayer's `LinuxMp3DecoderTests.cpp` must be linked with `main/Source/LinuxMp3Decoder.cpp` and needs an MP3 file as an argument (see its README). Device headers can be replaced by small stubs in `tests/stubs/`, so keep logic apart from widgets and drivers. The tests cover logic only. Code that touches hardware, LVGL, or the Tactility API needs an SDK build and a device or the simulator.

## App project structure

- `manifest.properties` (manifest v0.3) declares the id, the version, `target.platforms`, and one or more `app.N.*` entries (and `module.N.*`). Each entry names a `binary`, and that binary is a subfolder holding a CMake project. That is how one package ships several binaries:
  - Single-binary apps (MusicPlayer, Mastodon, Auth) keep their `CMakeLists.txt` and `main/` at the app root.
  - `TDeckMaxControl` has a UI app (`tdeckmaxcontrol/`) and a hidden, headless idle service (`tdeckmaxidle/`). They share `shared/TDeckMaxShared.h`.
  - `SMS` has a UI app (`sms/`) and a loadable module (`a7682e-module/`, the A7682E modem driver) that exposes a C API in `a7682e-module/include/a7682e/`. The UI calls the modem only through that API.
- Every `CMakeLists.txt` uses the SDK's `TactilitySDK.cmake` (`tactility_project_pre/post`, `tactility_component_register`) with sources from `main/Source/*.cpp`.
- `Libraries/AppLocalisation` is shared by the apps with a UI. Their translations are in `translations/<locale>.po` in the app root.
- Vendored code lives in `main/third_party/` (for example, minimp3 in MusicPlayer).
- `Mastodon` is a Mastodon client. `Mastodon/DESIGN.md` describes the design.

## LVGL and the app lifecycle

- LVGL callbacks already run with the LVGL lock held. Code on the app task must acquire `lvgl_lock()` for widget and timer operations. Release the lock before any app or stream teardown that might block.
- Results from a modal child app arrive through `APP_EVENT_RESULT`. Match the result's `launch_id` to the child.
- Keep an `AppStream`, its buffer, and its event group alive until unsubscribing has finished. Reap the child with `app_manager_stop()`. Don't reuse the stream until both steps have succeeded. If cleanup fails, keep the error and report it.
- Tactility has a system file selector that can select the folder that is currently open. Some SDK bundles leave out its C++ header, so check the target SDK and firmware before relying on it. MusicPlayer launches `tactility.fileselection` through the public app-start API with folder-only arguments.

## CI and publishing

`.github/workflows/main.yml` calls the reusable workflow of `TactilityAppPublisher` (a git submodule that is also the local copy of the publisher). It builds every app on every platform, which is ESP-IDF in a container for ESP targets and ARM emulation for `linux-aarch64`. Pushes to `main` publish to `apps/develop/<version>/`, pushes to `beta` to `apps/beta/<version>/` and pushes to `stable` to `apps/stable/<version>/` on S3 storage. `<version>` is the major version of the SDK, or its major and minor version before 1.0.0: `apps/develop/0.12/`, `apps/beta/0.12/` and `apps/stable/0.12/` for SDK 0.12.

- **Pull requests fail unless every changed app has a higher `version.code` and a different `version.name` in its manifest.** Bump both when you change an app, once per round of work (see `key-conventions.md`).
- All apps in one build must belong to the same catalog, which is set by their SDK version.
- Keep local publishing, build and test workflows in sync with the official publisher's behavior (see `TactilityAppPublisher/README.md`). When you change local building or testing, plan for the publisher's behavior to change as well.

## Rules for changes

1. Document every setup step, dependency and limitation that users will see in the affected app's `README.md`.
2. Keep every app's SDK compatibility manifest and its behavior as they are, unless a change is explicitly requested.
3. When documenting a vendored dependency, give a verified full upstream revision and describe any local modifications.

## Behavioral guidelines

Merged from the generic LLM coding guidelines. These bias toward caution over speed. For trivial tasks, use judgment.

### 1. Think Before Coding

**Don't assume. Don't hide confusion. Surface tradeoffs.**

Before implementing:
- State your assumptions explicitly. If uncertain, ask.
- If multiple interpretations exist, present them - don't pick silently.
- If a simpler approach exists, say so. Push back when warranted.
- If something is unclear, stop. Name what's confusing. Ask.

### 2. Simplicity First

**Minimum code that solves the problem. Nothing speculative.**

- No features beyond what was asked.
- No abstractions for single-use code.
- No "flexibility" or "configurability" that wasn't requested.
- No error handling for impossible scenarios.
- If you write 200 lines and it could be 50, rewrite it.

Ask yourself: "Would a senior engineer say this is overcomplicated?" If yes, simplify.

### 3. Surgical Changes

**Touch only what you must. Clean up only your own mess.**

When editing existing code:
- Don't "improve" adjacent code, comments, or formatting.
- Don't refactor things that aren't broken.
- Match existing style, even if you'd do it differently.
- If you notice unrelated dead code, mention it - don't delete it.

When your changes create orphans:
- Remove imports/variables/functions that YOUR changes made unused.
- Don't remove pre-existing dead code unless asked.

The test: Every changed line should trace directly to the user's request.

### 4. Goal-Driven Execution

**Define success criteria. Loop until verified.**

Transform tasks into verifiable goals:
- "Add validation" → "Write tests for invalid inputs, then make them pass"
- "Fix the bug" → "Write a test that reproduces it, then make it pass"
- "Refactor X" → "Ensure tests pass before and after"

For multi-step tasks, state a brief plan:
```
1. [Step] → verify: [check]
2. [Step] → verify: [check]
3. [Step] → verify: [check]
```

Strong success criteria let you loop independently. Weak criteria ("make it work") require constant clarification.

---

**These guidelines are working if:** fewer unnecessary changes in diffs, fewer rewrites due to overcomplication, and clarifying questions come before implementation rather than after mistakes.
