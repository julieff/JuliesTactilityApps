# SMS app design (T-Deck Max + A7682E)

Base Tactility has no A7682E support, so a kernel module drives the modem and
the app talks to that module. The module owns receiving, persistence and
notifications, so they work while the app is closed.

## Implemented

- The Mesh-style SMS home header has a signal-bars indicator followed by a
  settings button and a plus button that opens the new SMS composer. The
  settings page controls modem power and persistent SMS preferences. Back returns to the list and
  preserves the draft.
- History remains readable with the modem off. Existing queued messages wait
  in memory, new sends are rejected, and an active send finishes before power
  is cut. Unreadable boot settings keep the modem off while the module retries.
- Crossed-out bars mean the modem, SIM readiness or signal reading is
  unavailable. When the SIM is ready, low, medium and high correspond to
  AT+CSQ RSSI 0-10, 11-20 and 21-31; they do not confirm registration. SIM
  changes appear on the next signal poll, which can be delayed by modem work.
- The conversation list shows the most recently active conversation first,
  with an unread count and envelope. A conversation opens as aligned message rows with a
  composer; sending from the New SMS page opens the conversation.
- Sent messages are saved when the worker takes them from the send queue
  (sending, sent or failed). Received messages are scanned in bounded modem
  slot batches at the selected interval, saved, and only then deleted from the modem's preferred
  read/delete storage; a notification
  is posted according to the privacy setting and tapping it opens the conversation.
- Conversations are saved in the app data directory and survive reboots: one
  ring file per conversation exposes at most **200 messages** and at most 32
  conversations are kept. Lower retention limits are enforced by journaled,
  bounded background trimming; protected records are deferred.
- Settings are written asynchronously as checked alternating records. Confirmed
  conversation deletion writes a durable intent before removing journaled
  records, so interrupted deletion resumes. Pending sends and incoming modem
  deletion markers prevent deletion.
- The UI never does file I/O: the app task loads the open conversation and
  hands it to the UI through a mutex-protected generation; the list reads
  memory only.
- Limitations are in the app README: exact-number matching, ASCII text only,
  sending messages have an unknown outcome after a restart, no replies to
  alphanumeric senders, and no hardware validation yet.

```mermaid
flowchart TD
    subgraph Boot["Firmware startup"]
        B1[Tactility boots] --> B2[Kernel module a7682e loads at startup]
        B2 --> B3{Board is T-Deck Max?}
        B3 -- No --> B4[Module stays idle, registers no modem device]
        B3 -- Yes --> B5[Register UART and modem service; load saved power setting]
        B5 --> B8[Expose SMS API and load history]
        B5 --> B6{Power setting enabled?}
        B6 -- Yes --> B7["Power on and initialize modem"]
        B6 -- No or unavailable --> B9[Keep modem off]
        B7 -. failure .-> B9
    end

    subgraph App["SMS app (Apps/SMS)"]
        A1[Launch SMS app] --> A2{Running on T-Deck Max?}
        A2 -- No --> A3[Show 'Requires T-Deck Max' and stop app]
        A2 -- Yes --> A4{a7682e module and modem device present?}
        A4 -- No --> A5[Show 'Modem module missing' and stop app]
        A4 -- Yes --> A6[Connect to module, load stored conversations]
        A6 --> A12{Launched from notification?}
        A12 -- No --> A7[Conversation list UI]
        A12 -- Yes --> A11[Open matching conversation]
        A7 --> A8[Thread view]
        A8 --> A9[Compose and send]
        A7 --> A10[Signal indicator and modem settings]
        A11 --> A8
        W7[LVGL timer refreshes UI under LVGL lock]
    end

    subgraph Worker["Module worker task (runs independently of the app)"]
        W1[Queue outgoing messages] --> W2["AT+CMGS, wait for result"]
        W3[While powered on, poll at the selected interval] --> W9{New SMS on modem?}
        W9 -- No --> W3
        W9 -- Yes --> W4[Read and parse one modem slot in PDU mode]
        W4 --> W5[Persist to storage]
        W5 -- Success --> W12[Delete from preferred modem storage]
        W5 -- Failure: keep source copy --> W3
        W12 --> W3
        W5 --> W10["Post notification according to privacy setting<br/>&lt;notification/notification.h&gt;"]
        W10 --> W11[User taps notification]
        W2 --> W8[Persist to storage]
        W5 --> W6[Publish state under lock]
        W8 --> W6
    end

    B8 --> A4
    B8 --> W3
    A9 --> W1
    W11 --> A1
    W6 --> W7
    W7 --> A8
    W7 --> A7
```

## Notes

- Retention: the default is 200 messages; smaller selected limits remove older
  eligible records while retaining records protected by pending work.
- Board check: compare the running board/device identity against T-Deck Max
  before creating any UI or touching the modem. Refuse to start otherwise.
  The module performs the same check so it never drives pins on other boards.
- The module polls for SMS and posts notifications even when the app is closed.
  A notification tap launches the app and identifies the conversation to open.
- Keep AT I/O, storage, and parsing off the LVGL thread; bound message length
  and queue sizes, and use a generation counter so stale results are dropped.
- Explicitly rejected and unsubmitted sends are retried only when enabled;
  uncertain submission outcomes are never retried automatically.
