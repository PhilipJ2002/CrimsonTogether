#pragma once
// What a player shoots and throws, shown to the other one (common/fx_shot.h).
//
// The copy of a player plays the bow's action and no arrow leaves it: our client makes arrows for its own player
// only, the others' come from the server (docs/research/pendiente-proyectiles.md 4.2). So the sender passes on
// what its server says about its own player's, and the copy gets them here. They hurt nobody: our server knows no
// such shooter and ignores what our client reports about them; blows travel on their own (guest_hits.h).
//
// Also their buffs and elemental states (common/fx_state.h), and their rope on rocks, walls and actors: the message
// about it names a thing of the sender's PC, so it goes out again with the place in the world.
//
// On the wire: EventKind::Relay (u16 opcode + the message); what must not get lost: fx::must_arrive. A build that
// does not know these opcodes drops them.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace cdmp::net {

// Finds out where our own rope is hooked. Once, with the capture hooks.
void fx_install();
// Sniffer writer thread, every server->client packet: the Relay event to send for it, if any.
std::optional<std::vector<uint8_t>> fx_observe_s2c(const uint8_t* packet, size_t size);
// Every client->server packet: only a few log lines about what became of the shown arrows.
void fx_observe_c2s(const uint8_t* packet, size_t size);
// Network thread, a Relay event of the other player while their copy exists: false if it is not one of these.
// The arguments are puppet_event's.
bool fx_on_event(std::span<const uint8_t> event, int64_t ts_shift_ms, uint64_t delay_ms);
// Network thread. A new copy of them has none of the buffs the old one had.
void fx_copy_loaded();
// Network thread. A new connection: their game may have been started anew and count its shots from the start.
void fx_new_partner();
// The client's network thread, a packet that is about to go in: false if our game cannot take it now.
bool fx_may_go_in(std::span<const uint8_t> packet);

}  // namespace cdmp::net
