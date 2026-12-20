#pragma once
#include <cstdint>

// Board variant and the mapping from output power (dBm at the antenna port) to the
// SX1280's own power setting. Pure, host-tested.
//   STD:   no amplifier, chip -18..+13, output = chip.
//   PA:    amplifier of kPaGainDb (small-signal, measured on the bench 2026-12-20,
//          +/-3 dB), output +8..+20, chip = output - kPaGainDb. The top is capped at
//          kPaOutMaxDbm (the PA saturates near there; more is never legal), so the chip
//          stays at or below -6 dBm, well under kPaChipMaxDbm.
//   UNSET: not configured yet: chip -18..kUnsetMaxDbm, output = chip. The ceiling is the
//          pa board's own chip ceiling, so an unconfigured PA board stays at or below +20.
enum class Board : uint8_t { UNSET = 0, STD = 1, PA = 2 };

constexpr int kPaGainDb = 26, kPaChipMaxDbm = 3, kPaOutMaxDbm = 20;
constexpr int kUnsetMaxDbm = kPaOutMaxDbm - kPaGainDb;   // -6

void power_range(Board b, int& lo, int& hi);
int clamp_power(Board b, int out_dbm);
int8_t chip_dbm(Board b, int out_dbm);   // clamps first
const char* board_name(Board b);         // "unset" | "std" | "pa"
bool parse_board(const char* s, Board& out);   // "std" | "pa" only
