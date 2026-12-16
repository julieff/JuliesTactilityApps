# Music Player

Plays MP3 files from the SD card using Tactility's audio-stream driver.

## Features

- Browses folders and MP3 files on the SD card, starting at `/sdcard`
- Scans folders on a separate background worker, so playback is not interrupted, and lists at most 512 entries per folder; the saved resume track is always kept selectable
- Reads ID3 title, artist, and album tags, with the filename as a title fallback; the duration comes from the ID3 length tag, else the Xing/Info/VBRI header, else an estimate from the bitrate
- Previous, play/pause, and next controls; playback advances through the list
- Shuffle plays every track once in random order; repeat cycles between off, repeat all, and repeat one
- Playback progress
- A persistent mini-player bar opens a full-screen player when tapped
- A file button next to the current path selects a folder; Settings provides audio output, volume, and playback-resume controls

## Use

Use the file button next to the current path to choose a folder, or browse into a folder and tap a supported audio file to play it. Use the mini-player bar at the bottom to pause/resume or skip forward; tap elsewhere on that bar to open the full-screen player. Open Settings from the top-right button to change the audio output.

The app targets the platforms listed in its manifest and uses the SDK version selected by the repository's `tactility.properties` and branch. Playback requires a Tactility audio output device. ESP targets use Tactility's audio-decoder module; non-ESP targets use the bundled [minimp3](https://github.com/lieff/minimp3) decoder (CC0, revision `48e3a085f0e1a99446b34614e1e7f17f09dc2e82`). MPEG Layer III files with free-format bitrates are not supported; files must be smaller than 2 GiB.

## Resume playback

Turn on **Resume playback** in Settings to remember the last track and position. After reopening the app, press Play to continue; playback does not start automatically. Stopping (**Stop playback** in Settings, which also unlocks the audio output selection) and playing the same track also resumes it. Selecting another track replaces the saved position, and a finished track is cleared. Turning the switch off clears the saved position.

The position is saved when paused, stopped, or the app closes, and approximately every 15 seconds during playback. After an unexpected shutdown it can therefore be up to 15 seconds behind. Resume seeks directly to a nearby MP3 frame and decodes a short warm-up before playing. The original SD card and track must still be available; if the track has changed, it starts from the beginning.

## Linux decoder test

Compile `tests/LinuxMp3DecoderTests.cpp` with `main/Source/LinuxMp3Decoder.cpp` on a Linux host and pass an MP3 with at least 81 frames whose 81st frame contains a nonzero sample as the argument. The test compares resumed PCM with uninterrupted decoding and checks invalid input.
