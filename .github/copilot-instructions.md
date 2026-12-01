# Repository guidance

- `Apps/` contains independent Tactility app projects; follow an existing app's
  structure and the [Tactility app-development documentation](https://github.com/TactilityProject/TactilityDocs/tree/main/docs/main/app-development).
- Keep changes scoped to the affected app or tooling. Preserve each app's
  manifest, SDK compatibility, and existing behavior unless a change is requested.
- Document user-visible setup, dependencies, and limitations in the affected
  app's README. Validate changes with focused checks, respecting any request not
  to build or run tests.
- Set `IDF_PATH` to the ESP-IDF installation directory first. To activate ESP-IDF, run `. "$env:IDF_PATH\export.ps1"` in Windows PowerShell or `source "$IDF_PATH/export.sh"` in a Unix-like terminal before building or running ESP-IDF projects.