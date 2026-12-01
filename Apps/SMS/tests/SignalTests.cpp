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
}
