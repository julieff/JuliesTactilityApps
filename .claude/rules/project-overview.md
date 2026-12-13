# Project Overview

JuliesTactilityApps holds personal apps for Tactility, an operating system for the ESP32 microcontroller family (https://github.com/TactilityProject/Tactility). Each app is a folder in `Apps/` with a `manifest.properties`. Apps are built against the Tactility SDK with `tt` and run on devices and in the simulator. The official apps live in https://github.com/TactilityProject/TactilityApps, whose rules these files adopt.

Architectural decisions of Tactility are recorded in its `Documentation/adr/` folder (a local checkout is usually at `~/src/Tactility`). The rules here refer to them as "Tactility ADR NNNN". Read the relevant ADR before changing something it covers.
