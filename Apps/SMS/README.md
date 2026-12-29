# SMS

The SMS app lists conversations, shows a conversation as aligned message rows with
a composer, and has a New SMS page behind the + button. The header resembles
the Mesh app and has a signal indicator: bars show low (AT+CSQ RSSI 0-10),
medium (11-20), or high (21-31) only when the SIM reports ready; crossed-out
bars mean the modem, SIM readiness, or a signal reading is unavailable. Signal
updates are polled at the selected interval while idle and can be delayed by
other modem work, so SIM changes may not appear immediately. Bars do not
confirm network registration or SMS service. Modem and storage errors and
nonempty send queues are shown as status messages. Sent messages appear as "Sending...", then normally;
a message that could not be sent shows "Not sent". The UI does not claim
delivery.

When there is no modem, the app says whether the device booted in safe mode, the
modem driver failed to load, or no modem was found. The app needs SDK and
firmware 0.11.0 or newer.

The settings button beside + opens a modem power switch. Its setting is saved
across reboots; the modem is enabled by default for a new installation. Saved
conversations remain readable while it is off, but receiving and signal polls
stop and new messages cannot be sent. Messages already queued wait in memory
until the modem is on again; as before, the queue does not survive a reboot.
An active send finishes before power is cut, which can take up to two minutes.
The settings page reports pending changes and errors. If the saved setting
cannot be read at startup, the module keeps the modem off and retries.

The settings page also provides:

- **Notifications**: Full preview (the default), Generic (neither sender nor
  message is shown), or Off. Generic notifications still open the conversation.
  Changes affect new notifications only; already posted previews remain visible
  until dismissed. Receiving and history continue in all three modes.
- **Receive and signal polling**: 10 (default), 30, 60 or 120 seconds. Longer
  intervals reduce modem activity but delay detection. Modem work can delay polls.
- **Retry rejected sends**: on by default, with a 30-second delay. Turning it
  off marks rejected or definitely unsubmitted sends, including those waiting
  for retry, "Not sent". An uncertain submission is never automatically retried.
  Storage recovery is independent of this setting.
- **Messages per conversation**: 50, 100 or 200 (default). Reducing the limit
  requires confirmation and removes older eligible records in the background.
  Records awaiting modem deletion and conversations with queued sends are
  protected; trimming may be deferred until they are safe.
- **Delete conversation**: select one conversation and confirm. Deletion is
  refused while a send or modem deletion is pending for it. It runs in the
  background and resumes after restart if interrupted. It is not secure erasure
  of storage media.
- **Diagnostics**: modem power, SIM readiness, signal, circuit and LTE
  registration, and the last modem error. Unavailable or stale readings are
  identified. Signal and registration do not guarantee SMS service.

These settings are persistent and apply while the app is closed. The page shows
pending writes and errors; failed writes are retried. If settings cannot be
read, new notifications and automatic retries are paused until they are known,
but reception and history continue. If an unfinished deletion cannot be read
or completed, deletion is reported as unavailable; new sends and inbox polling
may be held to avoid losing messages until storage recovers. Persistence and
recovery depend on the filesystem and storage honoring `fsync` and rename.

## Conversations, receiving and notifications

The modem module does the work, so it also runs while the app is closed:

- **Receiving**: at the selected interval the module scans a bounded batch of
  slots in the modem's preferred read/delete storage, saves each message,
  and only then deletes it there. A
  notification is posted for every new message unless notifications are off.
  This includes messages already in that store before installation, even if
  the app has never been opened.
  Tapping it starts the app on that conversation. When the app is already open,
  it starts once more, and closing it returns to the one below. If the
  conversation was deleted meanwhile, it opens empty. If a new conversation with
  the same number replaced it, the conversation list opens instead. Messages
  that could not be saved stay in that storage and are retried.
- **Storage**: conversations are saved in the app's data directory
  (`<data>/appdata/julieff.sms/conversations`, one file per conversation) and
  survive reboots. The selected retention limit is at most **200 messages per
  conversation**. At most **32 conversations** are kept; a new
  one replaces the least recently active conversation.
- **Unread** conversations show a count and envelope in the list until their
  messages are shown. Opening a conversation marks all its messages as read,
  also those that are scrolled out of view. If that can't be saved, it is
  retried while the app is open.

Limitations:

- Messages are matched on the number as written, so `0612345678` and
  `+31612345678` are separate conversations.
- Characters outside printable ASCII in received text show as `?`. Unsupported
  or malformed message encodings remain in modem storage. Messages are limited
  to 160 displayed characters, and sending uses the driver's supported
  single-septet ASCII set.
- Alphanumeric senders (for example a bank name) can't be replied to.
- Messages that were still being sent when the device restarted or the module
  stopped are marked "Send outcome unknown": the send queue is only kept in memory.
- If an acknowledgement is lost after submission, the outcome is unknown and
  the message is not automatically retried, to avoid duplicate sends.
- Sender IDs with characters other than ASCII letters, digits and `+` remain
  in modem storage because they cannot be mapped safely to history files.
- If a deletion acknowledgement is lost or the device restarts before it is
  recorded, a byte-identical new message in the same slot can be mistaken for
  the old one.
- Pending markers from older versions lack a storage name and cannot be
  automatically reconciled. A matching message remains in modem storage.
  Named storage identity does not distinguish replacement SIM cards.
- Received messages are only seen while the modem is running and powered, and
  may take multiple polls to appear, depending on the storage size and slot.
- Storage can be unavailable shortly after boot. The status line then says so,
  and the module retries. Durability depends on the storage honouring `fsync`.

The modem driver is packaged as a separate kernel module binary in
[`a7682e-module`](./a7682e-module). It is T-Deck Max-only, claims UART1 on
GPIO10 (MCU TX) and GPIO11 (MCU RX), and uses XL9555 P00/P10 for modem power
and PWRKEY enable. The board does not expose a modem reset pin. The module
initializes the modem at 115200 baud and exports a bounded, asynchronous send
queue, the conversations and diagnostics. Explicitly rejected and unsubmitted
messages are retried while the module is running when retry is enabled.

The app and modem module are built and installed together as one package. The
app targets ESP32-S3 firmware and uses the SDK version selected by the
repository's `tactility.properties` and branch.

Build the app from the repository root:

```powershell
python tt.py app build --path Apps\SMS --architecture esp32s3
```

The SDK and T-Deck Max hardware are required to validate the module's UART and
GPIO behavior. The modem, receiving, notification and reboot-persistence paths
have been built but not tested on hardware. The storage and modem PDU parser
have host tests (see the module README).
