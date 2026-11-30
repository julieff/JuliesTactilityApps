---
applyTo: "Apps/**"
---

# Tactility apps

- Follow the [app-development documentation](https://github.com/TactilityProject/TactilityDocs/tree/main/docs/main/app-development), particularly the fundamentals, UI, input, and icon guides.
- Keep each app self-contained with its own manifest, CMake files, and source.
  Use the SDK version targeted by its manifest and only APIs exported by the
  matching firmware.
- Give every app with a UI both `icon.svg` and `icon_mono.svg` beside its
  manifest. Follow the icon-specific repository instructions.
- Use the window manager and keep app state outside the widgets: windows can be
  destroyed and rebuilt. Clear cached widget pointers when widgets are destroyed.
- Use the LVGL lock when updating widgets from an app task. Do not perform file
  or network operations on the LVGL thread or while holding the LVGL lock.
- Treat device probing, filesystem enumeration, preference I/O, HTTP requests,
  JSON parsing, and other potentially blocking work like file or network I/O:
  run it on the app task or a bounded worker, then publish results to the UI
  through synchronized state and an LVGL timer or event callback.
- Bound long-running background work and check for stop or shutdown between
  batches, including when parsing malformed or unexpectedly large input.
- Bound response-derived collections and text before allocating widgets or
  building display strings. Coalesce superseded requests and use a generation
  or equivalent check so stale worker results cannot overwrite newer UI state.
- Keep settings changes pending after an observable persistence failure so the
  worker can retry them; report the failure rather than implying success.
- Make layouts adapt to screen sizes and keep interactive controls usable with
  both touch and keyboard or directional input.
- Prefer a Tactility widget when one suits the purpose. For example, use a
  [Card](https://docs.tactilityproject.org/main/app-development/ui-widgets/#card)
  to make grouped content stand out from the window background.
- Handle service and resource errors explicitly. Document external services,
  connectivity requirements, and important limitations.
- For every user-visible limit, asynchronous behavior, or unavailable
  dependency, update the affected app README and report validation that could
  not run because of the local SDK or hardware environment.
