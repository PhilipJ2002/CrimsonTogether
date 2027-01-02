#pragma once
// Shared boss fights ([coop] share_story). A boss fight is a stage each game
// plays by itself (pendiente-jefes.md):
// - both of us are on that quest: each game has its own boss. Both keep theirs,
//   what either of us takes off it comes off the other's too, and when one
//   falls the other's is finished here, so each quest ends natively.
//   On 4090 only for a boss that a sequence brought in ([coop] share_bosses).
// - only the host is: the guest sees a copy (enemy_relay), hurts it by the boss
//   rules (guest_hits) and is told how the fight stands.
// Only while both players share (share_state.h). Messages go both ways.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace cdmp::net {

// [coop] enemy_hp_scale (common/coop_scaling.h): the other player's blows take 1/k off our boss.
void boss_set_hp_scale(float k);
// [coop] share_bosses: off, a 4090 boss stays each player's own (nothing of it is told or taken off).
void boss_set_story_bosses(bool on);
bool boss_story_bosses();
// Any thread. Why the game's own state keeps damage off this boss of ours now, also when it cannot be read; nullptr:
// nothing read does (common/boss_guard.h). Read only, and logged when the answer changes.
const char* boss_protected(uint32_t key);

// Sniffer writer thread: every packet (header included).
void boss_observe_s2c(const uint8_t* packet, size_t size);

// Network thread, every loop while sharing; then the messages to send (RelKind::Boss).
void boss_tick(bool in_world, uint32_t now_ms);
std::optional<std::vector<uint8_t>> boss_take_outgoing();
// Network thread: a message of the other player's.
void boss_on_message(const std::vector<uint8_t>& bytes, uint32_t now_ms);
// Network thread: sharing went off (link lost, another player, a box cleared).
void boss_reset();

// Any thread. A cutscene of our own game is on: nobody's hits may land meanwhile.
bool boss_cutscene();
// Any thread. Our own game has this boss (character key), alive: no copy of the host's on top.
bool boss_own_here(uint32_t variant);
// Any thread. We are in a boss fight of our own game: its stage decides by itself, so the host's
// quest steps wait (story_share.h).
bool boss_fight_here();

}  // namespace cdmp::net
