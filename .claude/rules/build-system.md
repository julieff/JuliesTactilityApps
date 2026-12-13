# Build System

Apps are built with `tt app build` against the Tactility SDK, with `tactility_component_register()` in `main/CMakeLists.txt`.

Apps get only the kernel and `app-module` by default. List every other SDK module that the app uses (including `lvgl-module`) in the `REQUIRES` of `tactility_component_register()` (Tactility ADR 0024). SDK 0.9.0+: the 0.9.0 SDK builds only the components listed in REQUIRES (its CMake sets COMPONENTS to main and TactilitySDK), so every UI binary lists lvgl-module and lvgl-window-manager-module. ADR 0024 is not in the local Tactility checkout, so check it there before relying on the rule.
