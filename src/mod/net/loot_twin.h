#pragma once
// The guest's rewards from the host's enemies: loot, experience, and the kill
// counted by its own quests, camps and challenges (docs/research/botin-invitado.md).
//
// A dead copy of the host's enemy exists only in the guest's client: its loot
// prompt gave nothing. When the guest took part in the kill, the guest's own
// server makes a "twin" of that enemy (SpawnCharacterCheatReq, spawn reason
// Cheat) at the copy's place, the twin's load never reaches the guest's
// client, and it dies there (the variant's loot rolled natively). The guest
// then loots "the copy": its interaction requests are sent to the twin, and the
// twin's loot messages come back named after the copy. The host sends no items,
// only "copy N died"; the guest decides with its own data (it hit that copy in
// the last 30 s, is within 30 m of it, a plain enemy variant, rate limits).
//
// Experience and credit come from one kill per copy, dealt by the guest as far
// as its server knows (loot_request.h, Kill): brought to 1 HP, then the guest's
// own blow or projectile. Its victim is the guest's own enemy behind that copy
// (suppress_twin_of) if there is one, the twin if not. The loot always comes from
// the twin: it lies where the copy died, while our own enemy stands (and its
// corpse stays hidden) where it spawned. If no way works, KillCheatReq: loot, no
// credit; but never on a quest's own enemy, which is given back alive instead.
// What stays alive has its own loot to give when we kill it: the copy gives none
// then, and that of a quest's own enemy comes only once it is dead.
// While quests are shared, our own enemy dies too when the host killed it alone.

#include <cstddef>
#include <cstdint>

namespace cdmp::net {

// [coop] guest_loot.
void loot_set_enabled(bool on);

// Sniffer writer thread: our own DoFrameEventReq (blows on copies: who earns
// the loot, and the pattern for the blows we build), and which of our requests
// really went out.
void loot_observe_c2s(const uint8_t* packet, size_t size);

// Network thread: a copy of the other player's enemy died here. True if a
// twin is on its way (the copy keeps its loot prompt); false: no loot here.
bool loot_on_copy_died(uint32_t copy, uint32_t variant, uint64_t delay_ms);
// Network thread, every loop: the kills under way; twins that never came.
void loot_tick();
// Network thread: the copy was removed.
void loot_forget_copy(uint32_t copy);
// Network thread: a dead copy whose twin is still to be looted (or on its
// way): its removal waits (the host's respawn sweep took them, 7 Oct night).
bool loot_keeps_copy(uint32_t copy);
// Any thread. The mod killed this enemy of our server (or is about to) because the copy of it died: no kill of the player's.
bool loot_made_this_kill(uint32_t enemy);
// Network thread: the other player changed or their copies went (copy keys are
// reused by a restarted host). The twins still alive die now.
void loot_reset();

// The game's network thread, every real server->client packet: true = do not
// deliver it (the twin's load and messages). May rewrite the packet in place.
// Also what our server answers to a kill under way (never taken out).
bool loot_filter_s2c(uint8_t* packet, uint16_t size);
// The game's thread posting a client->server packet: interaction requests on
// a copy go to its twin (rewritten in place); a blow of ours on living copies
// is given to an enemy being killed as well.
void loot_rewrite_c2s(uint8_t* packet, uint16_t size);

}  // namespace cdmp::net
