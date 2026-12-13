# Key Conventions

- Apps run on devices and in the simulator with the same code. Avoid `#ifdef ESP_PLATFORM` where possible: use the SDK's APIs (kernel, device types, modules), which work on both. Only guard code when there is no portable API for it, and keep the guarded part small.
- Apps translate with `tr("English text")` from `Libraries/AppLocalisation` (`<AppLocalisation.h>`), with the translations in the app's `translations/<locale>.po` (Tactility ADR 0012). Open them with `AppL10nScope` at the start of `main()`. See `app-names.md` for translated names and descriptions. (Not in the SDK 0.8.0 or 0.9.0 dev bundles checked for this repo yet: apply once the SDK provides it.)
- HTTP(S) goes through the http module (`<http/client.h>`, `<http/download.h>`, `<http/server.h>`). Don't use platform HTTP/TLS APIs such as `esp_http_client`. Connection options are fields of `HttpClientConfig` (Tactility ADR 0019).
- App manifests don't set `target.sdk`: `tt` takes `sdk.version` from `tactility.properties` and adds the suffix of the branch (see the root `CLAUDE.md`). Bump `version.code` and `version.name` of an app that changes.
