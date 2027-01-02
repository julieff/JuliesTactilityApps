# A7682E kernel module

This module is a T-Deck Max-only modem driver. It checks
for the board's XL9555 IO expander in the devicetree before claiming hardware, creates a
UART1 controller on GPIO10 (ESP32 TX, modem RXD) and GPIO11 (ESP32 RX, modem TXD), then claims XL9555 P00
and P10 for modem power and PWRKEY enable. The board pin map does not provide a
modem reset pin.

The module keeps its history and queue available independently of modem power.
It reads the saved power setting before turning on the modem; on a fresh
installation it defaults to on. Unreadable settings keep the modem off while
the worker retries. Power changes and their persistence are asynchronous;
errors are reported and failed writes are retried. When enabled, it powers the
modem, opens the UART at 115200 baud, waits for `AT`, then configures echo,
SIM readiness, signal/registration queries, text mode and new-message
indications. `a7682e_send_sms()` queues messages for a worker to
send with `AT+CMGS`. The queue is capped at four 160-character messages from
the driver's supported single-septet ASCII set, including the active message.
Rejected or unsubmitted messages are retried when retry is enabled. If the modem's acknowledgement
is lost after submission, the outcome is unknown and the message is not
automatically retried. The queue is volatile across
module/device restart.

Turning off waits for an active send to finish, then cuts modem power and pauses
polling and queued sends. New sends are rejected until the modem is on again.
Existing conversations remain accessible. The settings files use alternating
synced records; durability depends on the filesystem and storage honouring
`fsync` and rename. An invalid settings record leaves the modem off and is
reported rather than silently defaulting to on.

The same worker, at the selected 10, 30, 60 or 120 second interval while idle (a send or retry can delay
it):

- checks `AT+CPIN?` and, when the SIM is ready, polls `AT+CSQ` and publishes
  low (RSSI 0-10), medium (11-20), high (21-31), or unavailable. A missing,
  locked, non-ready or unconfirmed SIM, RSSI 99, or a failed query produces
  unavailable. SIM changes can take until the next poll (or longer while the
  worker is busy) to appear. It also queries circuit and LTE registration with
  `AT+CREG?` and `AT+CEREG?`; errors and malformed replies are unavailable.
  Stale readings are marked. Signal and registration do not guarantee SMS service;
- queries the preferred read/delete storage with `AT+CPMS?` and scans its
  slots with `AT+CMGR` in PDU mode. It saves each received message and only
  then deletes that slot with `AT+CMGD`. Initialization does not select SIM
  storage. Scanning is limited to eight slots or 1.5 seconds per poll, apart
  from an individual command's timeout; the next poll resumes at the next
  slot. Failed deletions do not prevent later slots from being scanned.
  Existing messages in the preferred store are also imported and deleted
  automatically, including before the app is opened;
- posts full or generic notifications, or suppresses them, according to the
  setting. Generic notifications still open the conversation. The action carries
  the identity of the conversation, so the app can tell when another one with
  the same number replaced it. Changing the
  setting does not alter already posted notifications. Notifications are
  dismissed when the module stops.

The worker loads independent checked two-slot SMS settings for notification
privacy, polling, retention and automatic send retry. Defaults apply only when
both settings records are missing. Read failures suppress notifications and
automatic retries until settings are known; writes are asynchronous and
retried, with status exposed to the UI. The modem power records are unchanged.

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
Every queued conversation is also protected from eviction and trimming. Smaller
retention limits are applied one journaled record at a time after the setting
has been saved; pending incoming records are not removed. Protected excess is
reported and trimming is retried.

Confirmed per-conversation deletion is refused while sends or incoming modem
deletions are pending. It records a synced deletion intent, journal-removes
records in bounded steps, and resumes after restart. New sends to the target
are rejected while deletion is pending and inbox polling is paused until it
finishes. If the deletion intent cannot be read, inbox polling and new sends
are held until it can be checked. File removal is not secure erasure.

The API (`a7682e/sms.h`) exports the conversations from memory (safe on the UI
thread) and reads a conversation or marks it read up to a given message with
file I/O (don't call these on the UI thread).

This module is built as the `a7682e-module` binary and included in the SMS app
package. Tactility starts package modules when the package is installed or
loaded at boot.

Host tests of the storage and the PDU parser: from `Apps/SMS`, run
`g++ -std=c++17 -I a7682e-module/include -I a7682e-module/main/Source tests/HistoryTests.cpp`
and execute the result.
For SIM readiness and signal tests, compile `tests/SignalTests.cpp` with
`g++ -std=c++17` and execute the result.
For power-setting tests, compile `tests/PowerSettingsTests.cpp` with the same
include paths as the history test and execute the result.
Compile `tests/MissingModemTests.cpp` with `g++ -std=c++17 -I tests/l10n` to test the message
for a missing modem, and `tests/PendingReadsTests.cpp` in the same way to test
that marking messages as read is retried. Use the history test's command with `tests/PowerServiceTests.cpp` to test the power
controller with simulated storage and hardware.
The same include paths also work for `SmsSettingsTests.cpp`,
`DeleteIntentTests.cpp`, `DiagnosticsTests.cpp` and `SendPolicyTests.cpp`.
