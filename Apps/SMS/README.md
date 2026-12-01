# SMS

The SMS app lists conversations, shows a conversation as message bubbles with
a composer, and has a New SMS page behind the + button. The header resembles
the Mesh app and has a signal indicator: bars show low (AT+CSQ RSSI 0-10),
medium (11-20), or high (21-31); crossed-out bars mean the modem or a signal
reading is unavailable. Sent messages appear as "Sending...", then normally;
a message that could not be sent shows "Not sent". The UI does not claim
delivery.

## Conversations, receiving and notifications

The modem module does the work, so it also runs while the app is closed:

- **Receiving**: about every 10 seconds the module lists the modem's stored
  messages, saves each one, and only then deletes it from the SIM. A
  notification with the sender and text is posted for every new message.
  Tapping it starts the app on that conversation (when the app is already
  open, nothing happens). Messages that could not be saved stay on the SIM and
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
- Characters outside printable ASCII in received text show as `?`. A sender
  that uses non-GSM characters can make the modem return the text as
  hexadecimal, which is shown as it is. Messages are limited to 160 characters
  from the driver's supported single-septet ASCII set, also when sending.
- Alphanumeric senders (for example a bank name) can't be replied to.
- Messages that were still being sent when the device restarted or the module
  stopped are marked "Not sent": the send queue is only kept in memory.
- Received messages are only seen while the modem is running and powered, and
  a message can take up to about 10 seconds to appear.
- Storage can be unavailable shortly after boot. The status line then says so,
  and the module retries.

The modem driver is packaged as a separate kernel module binary in
[`a7682e-module`](./a7682e-module). It is T-Deck Max-only, claims UART1 on
GPIO10 (MCU TX) and GPIO11 (MCU RX), and uses XL9555 P00/P10 for modem power
and PWRKEY enable. The board does not expose a modem reset pin. The module
initializes the modem at 115200 baud and exports a bounded, asynchronous send
queue, the conversations and the signal state. Failed sends are retried while
the module is running.

The app and modem module are built and installed together as one package. The
app targets the 0.8.0-dev SDK and ESP32-S3 firmware.

Build the app from the repository root:

```powershell
python tt.py app build --path Apps\SMS --architecture esp32s3
```

The SDK and T-Deck Max hardware are required to validate the module's UART and
GPIO behavior. The modem, receiving, notification and reboot-persistence paths
have been built but not tested on hardware. The storage and the modem listing
parser have host tests (see the module README).
