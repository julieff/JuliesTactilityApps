# Music Player

Plays MP3 files from the SD card using Tactility's audio decoder and audio-stream driver.

## Features

- Browses folders and MP3 files on the SD card, starting at `/sdcard`
- Scans folders on a separate background worker, so playback is not interrupted, and lists at most 512 entries per folder; the saved resume track is always kept selectable
- Reads ID3 title, artist, album, and duration tags, with the filename as a title fallback
- Play, pause, stop, previous, and next controls; playback advances through the list
- Playback progress
- A persistent mini-player bar opens a full-screen player when tapped
- A top-right Settings button provides folder, audio output, volume, and playback-resume controls

## Use

Browse into a folder and tap a supported audio file to play it. Use the mini-player bar at the bottom to pause/resume or skip forward; tap elsewhere on that bar to open the full-screen player. Open Settings from the top-right button to scan another folder or change the audio output.

MP3 decoding is provided by Tactility's ESP audio-decoder module, so this app is available on ESP32-S3, ESP32-P4, and ESP32-S3.1 targets with an audio output device. MPEG Layer III files with free-format bitrates are not supported; files must be smaller than 2 GiB.

## Resume playback

Turn on **Resume playback** in Settings to remember the last track and position. After reopening the app, press Play to continue; playback does not start automatically. Stopping and playing the same track also resumes it. Selecting another track replaces the saved position, and a finished track is cleared. Turning the switch off clears the saved position.

The position is saved when paused, stopped, or the app closes, and approximately every 15 seconds during playback. After an unexpected shutdown it can therefore be up to 15 seconds behind. Resume seeks directly to a nearby MP3 frame and decodes a short warm-up before playing. The original SD card and track must still be available; if the track has changed, it starts from the beginning.
