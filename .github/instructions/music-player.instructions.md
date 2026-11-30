---
applyTo: "Apps/MusicPlayer/**"
---

# Music Player

- The player supports MP3 only. Do not add other formats or change supported
  formats without an explicit request; update its README and manifest if they
  change.
- The targeted SDK's simple decoder does not seek in streaming mode. Resume
  uses MP3 frame decoding, saved byte offsets, and a short warm-up for the bit
  reservoir. Preserve fast resume; do not decode from the beginning of a track
  or seek to an arbitrary compressed byte offset.
- Persist resume settings and checkpoints in the app's user-data preferences,
  off the LVGL thread. Preserve retry after save failures, clear checkpoints
  when resume is disabled or a track finishes, and start over if the saved
  file identity or offsets no longer match. Resume is off by default; reopening
  the app restores the selection but does not start playback automatically.
- Run folder enumeration and ID3 metadata reads on the playback/app worker,
  never from an LVGL callback. Keep scans interruptible, cap directory work,
  and publish only the newest completed scan to the UI.
- Keep frame synchronization interruptible even for long invalid input, while
  preserving synchronization across batches and short gaps.
- Run the focused host tests in `Apps/MusicPlayer/tests/Mp3FrameTests.cpp` for
  frame parsing and resume-offset changes, and build the affected target with
  `tt app build` after activating ESP-IDF. Host tests and builds do not verify
  actual decoder behavior or resume latency; check those on a device when
  available and report when that check was not performed.
- For playback lifecycle or persistence changes, exercise normal EOF and queue
  advancement, empty or invalid input, failed-save retry, and stale checkpoints
  as relevant to the change.
