#pragma once
// The host's weather in the guest's game, next to the time of day and with the
// same switch and roles (time_sync.h, [coop] time_sync).

#include <cstddef>
#include <cstdint>
#include <optional>

#include "common/protocol.h"
#include "mod/net/time_sync.h"

namespace cdmp::net {

void weather_sync_set_mode(TimeSyncMode mode);
// Sniffer writer thread: every packet (header included).
void weather_observe_c2s(const uint8_t* packet, size_t size);
// Sender: an event to send now, if it is time to.
std::optional<proto::GameEvent> weather_sync_tick(uint32_t now_ms);
// Receiver: the other player's weather.
void weather_sync_on_event(const proto::GameEvent& ev);

}  // namespace cdmp::net
