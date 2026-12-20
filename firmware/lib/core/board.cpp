#include "board.h"
#include <cstring>

void power_range(Board b, int& lo, int& hi) {
    switch (b) {
    case Board::STD: lo = -18; hi = 13; break;
    case Board::PA:
        lo = -18 + kPaGainDb;
        hi = kPaChipMaxDbm + kPaGainDb < kPaOutMaxDbm ? kPaChipMaxDbm + kPaGainDb : kPaOutMaxDbm;
        break;
    default: lo = -18; hi = kPaChipMaxDbm; break;
    }
}

int clamp_power(Board b, int out_dbm) {
    int lo, hi;
    power_range(b, lo, hi);
    return out_dbm < lo ? lo : out_dbm > hi ? hi : out_dbm;
}

int8_t chip_dbm(Board b, int out_dbm) {
    const int out = clamp_power(b, out_dbm);
    return (int8_t)(b == Board::PA ? out - kPaGainDb : out);
}

const char* board_name(Board b) {
    switch (b) {
    case Board::STD: return "std";
    case Board::PA: return "pa";
    default: return "unset";
    }
}

bool parse_board(const char* s, Board& out) {
    if (!s) return false;
    if (!strcmp(s, "std")) { out = Board::STD; return true; }
    if (!strcmp(s, "pa")) { out = Board::PA; return true; }
    return false;
}
