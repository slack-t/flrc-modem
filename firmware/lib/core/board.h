#pragma once
#include <cstdint>

// Board variant and the mapping from output power (dBm at the antenna port) to the
// SX1280's own power setting. Pure, host-tested.
//   STD:   no amplifier, chip -18..+13, output = chip.
//   PA:    amplifier of about kPaGainDb (an estimate, not measured), output -1..+20,
//          chip = output - kPaGainDb, never above kPaChipMaxDbm.
//   UNSET: not configured yet: treated like a PA board for safety (chip <= +3).
enum class Board : uint8_t { UNSET = 0, STD = 1, PA = 2 };

constexpr int kPaGainDb = 17, kPaChipMaxDbm = 3;

void power_range(Board b, int& lo, int& hi);
int clamp_power(Board b, int out_dbm);
int8_t chip_dbm(Board b, int out_dbm);   // clamps first
const char* board_name(Board b);         // "unset" | "std" | "pa"
bool parse_board(const char* s, Board& out);   // "std" | "pa" only
