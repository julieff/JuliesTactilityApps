# SMS

The SMS app lists conversations, shows a conversation as message bubbles with
a composer, and has a New SMS page behind the + button. The header resembles
the Mesh app and has a signal indicator: bars show low (AT+CSQ RSSI 0-10),
medium (11-20), or high (21-31) only when the SIM reports ready; crossed-out
bars mean the modem, SIM readiness, or a signal reading is unavailable. Signal
updates are polled about every 10 seconds while idle and can be delayed by
other modem work, so SIM changes may not appear immediately. Bars do not
confirm network registration or SMS service. Modem and storage errors and
nonempty send queues are shown as status messages. Sent messages appear as "Sending...", then normally;
a message that could not be sent shows "Not sent". The UI does not claim
delivery.

## Conversations, receiving and notifications

The modem module does the work, so it also runs while the app is closed:

- **Receiving**: about every 10 seconds the module scans a bounded batch of
  slots in the modem's preferred read/delete storage, saves each message,
  and only then deletes it there. A
  notification with the sender and text is posted for every new message.
  This includes messages already in that store before installation, even if
  the app has never been opened.
  Tapping it starts the app on that conversation (when the app is already
  open, nothing happens). Messages that could not be saved stay in that storage and
  are retried.
- **Storage**: conversations are saved in the app's data directory
  (`<data>/appdata/julieff.sms/conversations`, one file per conversation) and
  survive reboots. At most **200 messages are kept per conversation**: a new
  message replaces the oldest. At most **32 conversations** are kept; a new
  one replaces the least recently active conversation.
- **Unread** conversations are marked with `*` in the list until opened.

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
queue, the conversations and the signal state. Explicitly rejected and
unsubmitted messages are retried while the module is running.

The app and modem module are built and installed together as one package. The
app targets the 0.8.0-dev SDK and ESP32-S3 firmware.

Build the app from the repository root:

```powershell
python tt.py app build --path Apps\SMS --architecture esp32s3
```

The SDK and T-Deck Max hardware are required to validate the module's UART and
GPIO behavior. The modem, receiving, notification and reboot-persistence paths
have been built but not tested on hardware. The storage and modem PDU parser
have host tests (see the module README).
