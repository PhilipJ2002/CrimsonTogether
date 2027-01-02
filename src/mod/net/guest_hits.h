#pragma once
// Piece 4 of host-authoritative enemies (docs/research/pieza4-capturas.md §6,
// pieza4-botin-reaccion.md §5): our blows on the copy of one of the other
// player's enemies hurt the real enemy in THEIR world.
//
// Both sides run the same code:
// - Learner: our own blows on our own enemies teach what each of our attacks
//   (accessor action hash + frame) costs on a defence-1.0 enemy ("base"),
//   which flags its result has, and keep its AttackTargetAck /
//   ApplyActionRestrictionAck as templates for the other side's copy of us.
// - Sender: a DoFrameEventReq of our player whose targets include enemy
//   copies (our server ignores those silently, pieza4-capturas.md §1.3)
//   becomes one GuestHit event per copy.
// - Owner of the enemy: applies the blow with attribution to its own player
//   (VaryStatCheatReq; a lethal blow goes down to 1 HP and is finished by a
//   collision of our player, a normal kill with skill XP and loot),
//   and injects the AttackTargetAck of that attack from the other player's
//   copy (the AI notices it), with the stagger when that attack staggers
//   ([coop] guest_hit_stagger: restriction + hit buff, pieza4-tambaleo.md).
//   A lethal blow gets none of that: the finishing hit's own AttackTargetAck is
//   turned, as it arrives, to come from the other player.
//   A boss only loses HP, never the last of it, and only while we share quests
//   and bosses: its stage decides how the fight goes on (common/hit_batch.h).
//   Any other enemy that a quest's stage placed dies like the rest, but only by
//   those hits of our own player, never by the cheat kill they fall back to.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "common/learnt_file.h"
#include "common/protocol.h"

namespace cdmp::net {

void guest_hits_set_enabled(bool on, bool stagger);
// [coop] finish_arrow: a lethal blow of the other player ends with our usual
// arrow (a normal death animation) instead of the collision. Off: the arrow did
// not kill in any logged kill on 4090, so it only delayed the death.
void guest_hits_set_finish_arrow(bool on);
// [coop] finish_swing, a trial against the thrown death: the collision's own AttackTargetAck reaches our client as
// one of our real swings (hit_batch.h). Off: never seen in game.
void guest_hits_set_finish_swing(bool on);
// [coop] finish_push: that message, and the reaction shown for their other blows, keep everything but the push, which
// becomes that of their own attack or a sword's, never a faster one (hit_batch.h, soften_knock). Off: never seen in
// game.
void guest_hits_set_finish_push(bool on);
// [coop] guest_hit_collision: a body or thing of ours that runs into a copy (AttackByCollisionReq, hit_batch.h) is
// passed on as a blow. Off: only logged. Never seen in game.
void guest_hits_set_collision(bool on);
// [coop] enemy_hp_scale (common/coop_scaling.h): an enemy of ours that the
// other player is fighting takes damage / k. 1 = off.
void guest_hits_set_hp_scale(float k);
// The other player's blow was applied to this enemy of ours in the last 3 s (any thread).
bool guest_hits_partner_blow_recent(uint32_t enemy);
// guest_hits_finish hit this enemy in the last 3.5 s: its death is the other player's kill, not ours (any thread).
bool guest_hits_finished(uint32_t enemy);
// Duel (minigames.h): while on, our damaging blows (base HP x1000 of the attack) are queued; the co-op
// loop takes those given within reach of the other player and sends them (network thread).
void guest_hits_set_duel(bool on);
std::vector<int32_t> guest_hits_take_duel_blows();
// CrimsonTogether_learnt.txt (learnt_store.cpp): what our attacks do and the enemies'
// defence. Learnt whether or not co-op hits are on, so playing alone counts too.
void guest_hits_learnt_get(LearntCombat& out);
void guest_hits_learnt_put(const LearntCombat& in);
// Our gear changed (local_capture): the next clean blows tell how much our
// attacks changed, and every attack learnt before is rescaled by that.
void guest_hits_on_gear_change();

// Sniffer writer thread.
void guest_hits_observe_c2s(const uint8_t* packet, size_t size);
void guest_hits_observe_s2c(const uint8_t* packet, size_t size);
// The AttackTargetAck of our finishing hit for the other player's kill, turned
// to come from them. The new size of `packet` (never more than `size`); 0: unchanged. The client's NetworkThread.
size_t guest_hits_aim_s2c(uint8_t* packet, size_t size);

// Co-op (network thread, every loop): GuestHit events to send; also applies
// the other player's hits that are due and finishes lethal ones.
std::vector<proto::GameEvent> guest_hits_take_events();
// Co-op (network thread): a GuestHit from the other player, about one of OUR
// enemies. Applied `delay_ms` later (the playout delay of their copy), from
// guest_hits_take_events.
void guest_hits_on_event(const proto::GameEvent& ev, uint64_t delay_ms);

// Network thread. Finishes an enemy of our own world as the other player's lethal blow does: down
// to 1 HP, then a hit of our own player, so it is a normal death (skill XP, loot, quest credit).
// Neither goes below the HP the game lets it fall to: a boss with a phase to go stays there, alive.
// False: nothing sent, ask again later (its HP is not known, the last one or a blow of either player may still
// be on its way, we are paused or in a cutscene, the world loads). No cheat kill if it survives: that is the
// caller's to decide. Not together with other HP you take off it: both could add up to its last.
// Asking is enough for the other player's blows to take nothing off a boss for 3.5 s.
bool guest_hits_finish(uint32_t enemy);

}  // namespace cdmp::net
