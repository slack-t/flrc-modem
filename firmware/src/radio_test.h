#pragma once
#include "sx1280.h"

// Raw radio tests driven by "rtest tx <n> <len>", "rtest rx <seconds>", "rtest stop";
// "rtest rssi_offset <dB>" weakens every RSSI reading (test only, not saved).
// The handler only queues the job; the task that owns the radio runs it through
// rtest_poll() and reports TXDONE / SUMMARY as RESP lines.
void rtest_register();
// Runs a pending job to completion; returns false if there was none.
bool rtest_poll(Sx1280& radio);
