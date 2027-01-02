// SPDX-License-Identifier: GPL-3.0-or-later
#include "SendPolicy.h"

#include <cassert>

int main() {
    using namespace a7682e_send_policy;
    assert(outcome(true, false, true, false) == Outcome::Sent);
    assert(outcome(false, true, true, true) == Outcome::Unknown);
    assert(outcome(false, true, true, false) == Outcome::Unknown);
    assert(outcome(false, false, true, true) == Outcome::WaitForRetry);
    assert(outcome(false, false, false, false) == Outcome::WaitForRetry);
    assert(outcome(false, false, true, false) == Outcome::Failed);
    assert(failWaitingSubmission(true, true, false));
    assert(!failWaitingSubmission(true, false, false));
    assert(!failWaitingSubmission(true, true, true));
    assert(!failWaitingSubmission(false, true, false));
}
