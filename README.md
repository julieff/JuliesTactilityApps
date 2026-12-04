# JuliesTactilityApps
Repository of my personal apps for Tactility project

To add this repo in Tactility add this url under Settings -> Software 

    https://julieff.github.io/JuliesTactilityApps/apps

## CI builds

The local publishing workflow uses the Tactility App Publisher for version
checks, packaging and Pages deployment. Its build action runs ESP-IDF with
access to the runner's Docker daemon and ARM emulation, which the SDK needs to
build linux-aarch64 apps. Keep the local workflow in sync with the publisher
when its publishing behavior changes.