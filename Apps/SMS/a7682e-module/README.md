# A7682E kernel module

This module is a T-Deck Max-only modem driver. It checks
for the board's XL9555 IO expander in the devicetree before claiming hardware, creates a
UART1 controller on GPIO10 (ESP32 TX, modem RXD) and GPIO11 (ESP32 RX, modem TXD), then claims XL9555 P00
and P10 for modem power and PWRKEY enable. The board pin map does not provide a
modem reset pin.

On start, it powers the modem, opens the UART at 115200 baud, waits for `AT`,
then configures echo, SIM readiness, signal/registration queries, text mode and
new-message indications. `a7682e_send_sms()` queues messages for a worker to
send with `AT+CMGS`. The queue is capped at four 160-character messages from
the driver's supported single-septet ASCII set. A failed send remains at the
queue head and is retried until success. The queue is volatile across
module/device restart.

The same worker, about every ten seconds while idle (a send or retry can delay
it):

- polls `AT+CSQ` and publishes low (RSSI 0-10), medium (11-20), high (21-31),
  or unavailable (including RSSI 99 or a failed query);
- lists the modem's messages with `AT+CMGL="ALL"`, saves each received one,
  and only then deletes it with `AT+CMGD`. A message that says "OK" itself
  doesn't end the listing, since only the last line does. A message that can't
  be saved stays on the SIM, and a message that was saved but not deleted is
  recognised as a duplicate and not stored or notified again;
- posts a notification for each new message, whose action starts the SMS app
  on that conversation. Notifications are dismissed when the module stops.

Conversations are stored by `History.h` in
`<data>/appdata/julieff.sms/conversations`, one file per conversation, as a
ring of 200 fixed-size slots: a new message overwrites the oldest one, nothing
is moved or rewritten, and a checksum per slot means an interrupted write can
only lose the slot that was being overwritten. Message states (unread, read,
sending, sent, failed) are changed with a one-byte write. Sending messages
found when the module starts are marked failed. At most 32 conversations are
kept. The storage is read when the worker starts and retried until the file
system is available.

The API (`a7682e/sms.h`) exports the conversations from memory (safe on the UI
thread) and reads a conversation or marks it read with file I/O (don't call
these on the UI thread).

This module is built as the `a7682e-module` binary and included in the SMS app
package. Tactility starts package modules when the package is installed or
loaded at boot.

Host tests of the storage and the listing parser: from `Apps/SMS`, run
`g++ -std=c++17 -I a7682e-module/include -I a7682e-module/main/Source tests/HistoryTests.cpp`
and execute the result.
