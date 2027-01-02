// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace a7682e_send_policy {

enum class Outcome { Sent, Unknown, Failed, WaitForRetry };

inline Outcome outcome(bool success, bool unknown, bool settingsReady, bool retryEnabled) {
    if (success) return Outcome::Sent;
    if (unknown) return Outcome::Unknown;
    if (settingsReady && !retryEnabled) return Outcome::Failed;
    return Outcome::WaitForRetry;
}

inline bool failWaitingSubmission(bool waitingForSubmission, bool settingsReady, bool retryEnabled) {
    return waitingForSubmission && settingsReady && !retryEnabled;
}

} // namespace a7682e_send_policy
