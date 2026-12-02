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
the driver's supported single-septet ASCII set, including the active message.
Rejected or unsubmitted messages are retried. If the modem's acknowledgement
is lost after submission, the outcome is unknown and the message is not
automatically retried. The queue is volatile across
module/device restart.

The same worker, about every ten seconds while idle (a send or retry can delay
it):

- checks `AT+CPIN?` and, when the SIM is ready, polls `AT+CSQ` and publishes
  low (RSSI 0-10), medium (11-20), high (21-31), or unavailable. A missing,
  locked, non-ready or unconfirmed SIM, RSSI 99, or a failed query produces
  unavailable. SIM changes can take until the next poll (or longer while the
  worker is busy) to appear; signal does not confirm network registration;
- queries the preferred read/delete storage with `AT+CPMS?` and scans its
  slots with `AT+CMGR` in PDU mode. It saves each received message and only
  then deletes that slot with `AT+CMGD`. Initialization does not select SIM
  storage. Scanning is limited to eight slots or 1.5 seconds per poll, apart
  from an individual command's timeout; the next poll resumes at the next
  slot. Failed deletions do not prevent later slots from being scanned.
  Existing messages in the preferred store are also imported and deleted
  automatically, including before the app is opened;
- posts a notification for each new message, whose action starts the SMS app
  on that conversation. Notifications are dismissed when the module stops.

Conversations are stored by `History.h` in
`<data>/appdata/julieff.sms/conversations`, one ring file per conversation,
with 200 visible messages and one spare slot. Incoming messages also have a
sidecar containing their exact modem slot and PDU. History and identity writes
use a synced undo journal of the affected file sectors; recovery runs
before history is indexed. The modem copy is deleted only after the history
and identity have been synced. This relies on the filesystem and storage
honouring `fsync`; it cannot protect against failed or corrupted media.
Message states (unread, read,
sending, sent, failed, unknown) are changed with a one-byte write. Sending messages
found when the module starts are marked unknown. At most 32 conversations are
kept. The storage is read when the worker starts and retried until the file
system is available.

Received sender IDs containing characters other than ASCII letters, digits and
`+` cannot be safely mapped to a history file and are left in modem storage.
Unsupported or malformed PDUs are also left in modem storage. A failed
deletion is retried using the stored exact identity. Once deletion is
acknowledged, that identity is retired so a later identical message can be
saved. A confirmed empty slot or a different PDU in the same named storage
also retires its old pending marker. Read errors leave markers unchanged.
Markers created by older versions do not include the storage name and cannot
be safely reconciled; an exact match is left on the modem. Storage identity
uses the modem's storage name and does not distinguish replacement SIM cards.
If deletion succeeded but its acknowledgement was lost or the device
restarted before retirement, an identical replacement in the same slot is
indistinguishable from the original and is treated as a duplicate. Pending
deletions are not evicted to make room for new conversations. A conversation
whose oldest ring slot is still awaiting deletion can temporarily reject new
messages until that deletion is resolved.
An active outgoing record is protected from retention until its result is saved.

The API (`a7682e/sms.h`) exports the conversations from memory (safe on the UI
thread) and reads a conversation or marks it read with file I/O (don't call
these on the UI thread).

This module is built as the `a7682e-module` binary and included in the SMS app
package. Tactility starts package modules when the package is installed or
loaded at boot.

Host tests of the storage and the PDU parser: from `Apps/SMS`, run
`g++ -std=c++17 -I a7682e-module/include -I a7682e-module/main/Source tests/HistoryTests.cpp`
and execute the result.
For SIM readiness and signal tests, compile `tests/SignalTests.cpp` with
`g++ -std=c++17` and execute the result.
