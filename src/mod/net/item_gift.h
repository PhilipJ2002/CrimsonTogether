#pragma once
// Giving the other player an item: it leaves our inventory and arrives in
// theirs, once, whatever happens to the link in between.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace cdmp::net {

// Sniffer writer thread: every packet (header included).
void items_observe_c2s(const uint8_t* packet, size_t size);
void items_observe_s2c(const uint8_t* packet, size_t size);

// Network thread, every loop while linked; then the messages to send (RelKind::Item).
void items_tick(bool in_world, uint32_t now_ms);
std::optional<std::vector<uint8_t>> items_take_outgoing();
// Network thread: a message of the other player's.
void items_on_message(const std::vector<uint8_t>& bytes, uint32_t now_ms);
// Network thread: the link was lost or the other player changed.
void items_reset();

// [coop] gift_log: once, two hooks and a thread that only write to the log, for giving gear later. `stop`: the
// event that ends the thread.
void items_log_install(void* stop);

}  // namespace cdmp::net
