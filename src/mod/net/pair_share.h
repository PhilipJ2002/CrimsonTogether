#pragma once
// Riders and archers in towers. They cannot be copied to the other player (their record hangs from
// the mount or the tower: pendiente-jinetes-animales.md), but both worlds have the same one, from
// the same spawn. Each of us keeps our own, and what either of us takes off it comes off both; when
// one falls, the other's is finished too (rules: common/pair_state.h). No quest is involved, so it
// needs no sharing switch. Both directions (RelKind::Pair).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace cdmp::net {

// Sniffer writer thread: every packet (header included).
void pairs_observe_s2c(const uint8_t* packet, size_t size);
void pairs_observe_c2s(const uint8_t* packet, size_t size);

// Network thread, every loop while linked; then the messages to send.
void pairs_tick(bool in_world, uint32_t now_ms);
std::optional<std::vector<uint8_t>> pairs_take_outgoing();
// Network thread: a message of the other player's.
void pairs_on_message(const std::vector<uint8_t>& bytes, uint32_t now_ms);
// Network thread: the link was lost or the other player changed.
void pairs_reset();

}  // namespace cdmp::net
