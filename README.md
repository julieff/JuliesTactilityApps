# JuliesTactilityApps
Repository of my personal apps for Tactility project

To add this repo in Tactility add this url under Settings -> Software 

    https://julieff.github.io/JuliesTactilityApps/apps

## CI builds

The Tactility App Publisher builds pull requests and pushes to `main`, `beta`,
and `stable`. The SDK version comes from `tactility.properties`: `main` and
other development branches use the `-dev` SDK, `beta` uses the latest beta,
and `stable` uses the release SDK. Pull requests use the channel of their
target branch. Only pushes to `beta` publish, to GitHub Pages; `main` and
`stable` only build. Create or update `beta` only after a beta SDK is available
and the apps have been verified against it.

Pages replaces the entire site on deployment. The first beta deployment removes
the old `apps/0.8.0/` catalog; it cannot retain both beta and stable catalogs
with this workflow. Supporting both requires a hosting setup that preserves
multiple catalogs. The repository URL above stays the same.

The build action runs ESP-IDF and uses ARM emulation to build linux-aarch64
apps. Keep the workflow in sync with the publisher when its behavior changes.