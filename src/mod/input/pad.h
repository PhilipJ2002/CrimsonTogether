#pragma once
// The button a player holds to revive the other one: E on the keyboard, A on an Xbox pad (and on every pad
// Steam Input shows as one), cross on a PlayStation pad. Only looks: the game gets the same press.

#include "common/pad_state.h"

namespace cdmp::input {

// Is the revive button down? This call reads the devices (every 10 ms at most, 0.1 ms each time), so make it
// every tick, also while nobody is down: that is how last_device() knows. Always from the same thread.
bool revive_held();

// What the player used last. Any thread.
pad::Device last_device();

}  // namespace cdmp::input
