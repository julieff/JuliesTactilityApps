# Repository Guidance (OpenCode Agent Instructions)

This document outlines critical setup, development flow, and tooling conventions specific to JuliesTactilityApps that an agent must follow. Adherence to these points prevents common errors in build, testing, and feature implementation.

## 🛠️ Essential Setup & Environment Quirk
The entire project relies on the ESP-IDF toolchain for building `Apps/` components. **Never** attempt to compile or run ESP-IDF related code without properly sourcing the environment variables.

1.  **Set Path:** First, set `IDF_PATH` to the correct ESP-IDF installation directory.
2.  **Activate Env:** Then, activate the environment using the appropriate script *before* any build commands:
    *   **Windows PowerShell:** `. "$env:IDF_PATH\export.ps1"`
    *   **Unix Shell (Bash/Zsh):** `source "$IDF_PATH/export.sh"`

## 📦 Development & Architecture Boundaries
*   **App Scope:** The `Apps/` directory contains independent Tactility app projects (`HelloWorld`, `MusicPlayer`, etc.). All changes must be scoped to the single affected application or utility module.
*   **Source of Truth:** Always reference the official [Tactility App-Development documentation](https://github.com/TactilityProject/TactilityDocs/tree/main/docs/main/app-development) for architectural guidelines, even when modifying local code.

## 🧪 Build & Testing Context
*   **Target Platform:** The primary build target requires ESP-IDF and ARM emulation (`linux-aarch64 apps`).
*   **Workflow Sync:** Local publishing workflows (via `TactilityAppPublisher`) must be kept in sync with the official publisher's behavior. Any change to local testing/building should anticipate potential changes in the publisher.

## ✨ Best Practices for Changes
When making modifications:
1.  Document all user-visible setup steps, dependencies, and limitations within the affected app's `README.md`.
2.  Preserve the existing SDK compatibility manifest and behavior of every app unless a change is explicitly requested.