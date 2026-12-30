#pragma once
// Shared quests ([coop] share_story): a quest step that happens in the host's
// game also happens in the guest's, once the guest's own story is at that step
// and the guest is near the host; until then it waits, unless the host is long
// done with that quest. A stage that a boss leads each game plays itself. The
// rules: common/story_steps.h; when both share: share_state.h.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace cdmp::net {

// Sniffer writer thread: every packet (header included).
void story_observe_c2s(const uint8_t* packet, size_t size);
void story_observe_s2c(const uint8_t* packet, size_t size);

// Network thread, every loop while sharing; then the messages to send (RelKind::Story).
void story_tick(bool in_world, uint32_t now_ms);
std::optional<std::vector<uint8_t>> story_take_outgoing();
// Network thread: a message of the host's.
void story_on_message(const std::vector<uint8_t>& bytes, uint32_t now_ms);
// Network thread: sharing went off (link lost, another player, a box cleared).
void story_reset();

}  // namespace cdmp::net
