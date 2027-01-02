// SPDX-License-Identifier: GPL-3.0-or-later
#include "../a7682e-module/include/a7682e/signal.h"

#include <cassert>

int main() {
    assert(a7682e_signal_from_response("\r\n+CSQ: 0,99\r\nOK\r\n") == A7682E_SIGNAL_LOW);
    assert(a7682e_signal_from_response("+CSQ: 10,0\r\n") == A7682E_SIGNAL_LOW);
    assert(a7682e_signal_from_response("+CSQ: 11,7\r\n") == A7682E_SIGNAL_MEDIUM);
    assert(a7682e_signal_from_response("+CSQ: 20,99\r\n") == A7682E_SIGNAL_MEDIUM);
    assert(a7682e_signal_from_response("+CSQ: 21,0\r\n") == A7682E_SIGNAL_HIGH);
    assert(a7682e_signal_from_response("+CSQ: 31,0\r\n") == A7682E_SIGNAL_HIGH);
    assert(a7682e_signal_from_response("+CSQ: 99,99\r\n") == A7682E_SIGNAL_UNAVAILABLE);
    assert(a7682e_signal_from_response("+CSQ: 32,0\r\n") == A7682E_SIGNAL_UNAVAILABLE);
    assert(a7682e_signal_from_response("+CSQ: -1,0\r\n") == A7682E_SIGNAL_UNAVAILABLE);
    assert(a7682e_signal_from_response("+CSQ: 15,8\r\n") == A7682E_SIGNAL_UNAVAILABLE);
    assert(a7682e_signal_from_response("+CSQ: 15,0garbage\r\n") == A7682E_SIGNAL_UNAVAILABLE);
    assert(a7682e_signal_from_response("OK\r\n") == A7682E_SIGNAL_UNAVAILABLE);

    const char* ready = "\r\n+CPIN: READY\r\n\r\nOK\r\n";
    const char* high = "\r\n+CSQ: 25,99\r\n\r\nOK\r\n";
    assert(a7682e_sim_is_ready(ready));
    assert(a7682e_sim_is_ready("+CPIN: READY"));
    assert(!a7682e_sim_is_ready(nullptr));
    assert(!a7682e_sim_is_ready("\r\n+CME ERROR: 10\r\n"));
    assert(!a7682e_sim_is_ready("\r\n+CPIN: SIM PIN\r\nOK\r\n"));
    assert(!a7682e_sim_is_ready("\r\n+CPIN: READYING\r\nOK\r\n"));
    assert(!a7682e_sim_is_ready("\r\nother +CPIN: READY\r\nOK\r\n"));
    assert(!a7682e_sim_is_ready("\r\nOK\r\n"));

    A7682eSignal signal = a7682e_signal_from_responses(ready, high);
    assert(signal == A7682E_SIGNAL_HIGH);
    signal = a7682e_signal_from_responses("\r\n+CME ERROR: 10\r\n", high);
    assert(signal == A7682E_SIGNAL_UNAVAILABLE);
    signal = a7682e_signal_from_responses(nullptr, high);
    assert(signal == A7682E_SIGNAL_UNAVAILABLE);
    signal = a7682e_signal_from_responses("\r\n+CPIN: SIM PIN\r\n", high);
    assert(signal == A7682E_SIGNAL_UNAVAILABLE);
    signal = a7682e_signal_from_responses(ready, nullptr);
    assert(signal == A7682E_SIGNAL_UNAVAILABLE);
    signal = a7682e_signal_from_responses(ready, "+CSQ: 99,99\r\n");
    assert(signal == A7682E_SIGNAL_UNAVAILABLE);
    signal = a7682e_signal_from_responses(ready, "+CSQ: 10,0\r\n");
    assert(signal == A7682E_SIGNAL_LOW);
    signal = a7682e_signal_from_responses(ready, "+CSQ: 11,0\r\n");
    assert(signal == A7682E_SIGNAL_MEDIUM);
}
