// SPDX-License-Identifier: GPL-3.0-or-later
#include "Diagnostics.h"

#include <cassert>

int main() {
    using a7682e_diagnostics::registration;
    assert(registration("\r\n+CREG: 0,1\r\nOK\r\n", "+CREG:") == 1);
    assert(registration("\r\n+CEREG: 2,5,\"1234\",\"abcd\",7\r\nOK\r\n", "+CEREG:") == 5);
    assert(registration("\r\n+CREG: 2\r\nOK\r\n", "+CREG:") == -1);
    assert(registration("\r\n+CREG: 0,99\r\nOK\r\n", "+CREG:") == -1);
    assert(registration("\r\n+CREG: 0,1bad\r\nOK\r\n", "+CREG:") == -1);
    assert(registration("\r\nERROR\r\n", "+CEREG:") == -1);
    assert(registration(nullptr, "+CREG:") == -1);
    assert(a7682e_diagnostics::simNotReady("\r\n+CPIN: SIM PIN\r\nOK\r\n"));
    assert(a7682e_diagnostics::simNotReady("\r\n+CPIN: PH-NET PUK\r\nOK\r\n"));
    assert(!a7682e_diagnostics::simNotReady("\r\n+CPIN: READY\r\nOK\r\n"));
    assert(!a7682e_diagnostics::simNotReady("\r\n+CPIN: SIM PIN extra\r\nOK\r\n"));
    assert(!a7682e_diagnostics::simNotReady(nullptr));
}
