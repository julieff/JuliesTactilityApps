# Repository Guidance (OpenCode Agent Instructions)

This document outlines critical setup, development flow, and tooling conventions specific to JuliesTactilityApps that an agent must follow. Adherence to these points prevents common errors in build, testing, and feature implementation.

## 🛠️ Essential Setup & Environment Quirk
ESP targets require the ESP-IDF toolchain. **Never** attempt to compile or run ESP-IDF related code without properly sourcing the environment variables in the same shell as the build:

1.  **Set Path:** First, set `IDF_PATH` to the correct ESP-IDF installation directory.
2.  **Activate Env:** Then, activate the environment using the appropriate script *before* any build commands:
    *   **Windows PowerShell:** `. "$env:IDF_PATH\export.ps1"`
    *   **Unix Shell (Bash/Zsh):** `source "$IDF_PATH/export.sh"`

Simulator builds use their matching host toolchain instead. On Windows, build Linux simulator targets in WSL; native Linux hosts can use their Linux toolchain. Cross-compiling `linux-aarch64` may require a container engine.

The repository's `tt.py` selects an SDK from a project manifest (at the repository root it may select the first app manifest), or uses the configured local SDK cache. `TACTILITY_SDK_PATH`, when set for `tt`, points to an SDK release root containing `sdk/<version>/`, not directly to a platform SDK directory. Check the actual SDK headers and matching firmware exports: a version label, particularly a `-dev` version, does not guarantee a particular API is present.

For Windows PowerShell, select an explicit ESP architecture, for example:

```powershell
python tt.py app build --path Apps\SlovakiaTransit --architecture esp32s3
```

Some SDK tool builds use `os.uname()` when checking simulator targets, which fails on Windows; avoid an all-platform build there unless the installed tool has been verified to support it.

## 📦 Development & Architecture Boundaries
*   **App Scope:** The `Apps/` directory contains independent Tactility app projects (`HelloWorld`, `MusicPlayer`, etc.). All changes must be scoped to the single affected application or utility module.
*   **Source of Truth:** Always reference the official [Tactility App-Development documentation](https://github.com/TactilityProject/TactilityDocs/tree/main/docs/main/app-development) for architectural guidelines, even when modifying local code.

## LVGL and App Lifecycle
*   LVGL callbacks already run with the LVGL lock. App-task code must acquire `lvgl_lock()` for widget and timer operations, and release it before potentially blocking app or stream teardown.
*   Modal child results arrive through `APP_EVENT_RESULT`; match the result's `launch_id` to the child. Keep an `AppStream`, its buffer, and its event group alive until unsubscribe completes, and reap the child with `app_manager_stop()`. Prevent stream reuse until both steps succeed; preserve and report failures for cleanup.
*   Tactility has a system file selector that can select the currently open folder. Some SDK bundles omit its C++ header; check the target SDK and firmware before relying on it. MusicPlayer launches `tactility.fileselection` through the public app-start API with folder-only arguments.

## 🧪 Build & Testing Context
*   **Target Platform:** ESP targets require ESP-IDF; Linux simulator cross-builds may require ARM emulation.
*   **Workflow Sync:** Local publishing workflows (via `TactilityAppPublisher`) must be kept in sync with the official publisher's behavior. Any change to local testing/building should anticipate potential changes in the publisher.

## ✨ Best Practices for Changes
When making modifications:
1.  Document all user-visible setup steps, dependencies, and limitations within the affected app's `README.md`.
2.  Preserve the existing SDK compatibility manifest and behavior of every app unless a change is explicitly requested.
3.  When documenting vendored dependencies, use a verified full upstream revision and account for local modifications.