#pragma once
#include "settings.h"

// Starts the task that owns the radio and runs the link (core 1).
void link_start(const Settings& s, uint16_t session);
