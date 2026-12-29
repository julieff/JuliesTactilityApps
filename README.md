# JuliesTactilityApps
Repository of my personal apps for Tactility project

To add this repo in Tactility add this url under Settings -> Software 

    https://apps.s3.julieff7.ynh.fr/apps

## CI builds

The Tactility App Publisher builds pull requests and pushes to `main`, `beta`,
and `stable`. The SDK version comes from `tactility.properties`: `main` and
other development branches use the `-dev` SDK, `beta` uses the latest beta,
and `stable` uses the release SDK. Pull requests use the channel of their
target branch. Only pushes to `main` and `beta` publish, to S3;
`stable` only builds. Create or update `beta` only after a beta SDK is available and the apps have been verified against it.