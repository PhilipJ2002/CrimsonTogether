#pragma once
// The RECEIVING side of a remote player: a copy of another player's
// character loaded into this game (MMO code path: the client believes the
// server sent another player) and driven by that player's game events.
//
// Spawn injects the sender's two ActorLoadDataAck packets (user-owned actor
// + body) with fresh keys of ours. Events (local_capture.h) become the Acks a
// server would have relayed (MoveActorAck, StartActionAck, RotateActorAck,
// UpdateWallUpDataAck), queued and injected on the client's NetworkThread
// (deliver_ours in troc_sniffer.cpp).
//
// Feed events from ONE thread only (the sniffer's writer thread for the
// mirror, the network thread for co-op).

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include "common/protocol.h"

namespace cdmp::net {

// Which of the other player's steps go into the copy's buffer. The client keeps 30 positions per character
// (StartActions share them) and beyond that drops the oldest and jumps, and up to 400 ms of steps wait there: a
// game above 75 fps sent more than fit (saltos-copia-anfitrion.md P2). So one step per 16 ms on average, each up to
// 12 ms early: up to 60 fps all of them go in, with uneven frames too. A new parent, or a clock that went back
// (their game started again), always goes in. The very last step before a stop can be left out: the action that
// stops them says where.
class StepThinner {
public:
    static constexpr uint64_t kGapMs = 16, kEarlyMs = 12;
    bool take(uint64_t ts, uint32_t parent) {
        const bool same = ts >= ts_ && parent == parent_;
        if (same && ts + kEarlyMs < next_) return false;
        next_ = (same ? std::max(ts, next_) : ts) + kGapMs;
        ts_ = ts;
        parent_ = parent;
        return true;
    }

private:
    uint64_t ts_ = 0, next_ = 0;
    uint32_t parent_ = 0;
};

// Any thread. Queue the load of a copy of the sender; false (with a log line)
// if a puppet already exists.
bool puppet_spawn(const proto::SpawnInfo& info);
// 0.5.91: log where the sender's keys sit in their load, with the bytes around them
// (once, when the copy keeps failing to appear; common/key_context.h).
void puppet_log_key_context(const proto::SpawnInfo& info);
// Any thread. Queue its removal (with fade-out); false if there is none.
bool puppet_remove();
bool puppet_spawned();
// True while this game sits paused in a menu (its clock stopped).
bool puppet_local_paused();
// True once after the sender dismounted: without a real link to a horse the
// copy stays stuck in the dismount pose (live tests), so co-op reloads it.
bool puppet_take_reload_request();
// Where that reload should put the copy, if a jumping Move of theirs asked for it
// in the last 3 s (their new place; their state position may still be the old one).
std::optional<proto::Vec3> puppet_take_reload_at();
// Ask co-op to reload the copy where the sender is (any thread).
void puppet_request_reload();
// A copy of one of the sender's enemies (enemy_relay.h): its load, keys
// already translated, moved by the puppet offset, plus its recent actions
// (n x 725-byte StartActionReq, oldest first) queued right behind it. `now_at`: where the enemy stands by now
// (nullopt: where its load says). False: not loaded. Network thread.
bool puppet_spawn_enemy(uint32_t copy_key, std::vector<uint8_t> load, std::vector<uint8_t> action_req,
                        const std::optional<proto::Vec3>& now_at);
// The same actions again (StartActionAck, stamped with our game clock now),
// due at `due_ms` (steady clock; 0 = now). Returns how many went in the queue.
// Network thread.
int puppet_enemy_start_actions(const std::vector<uint8_t>& action_req, uint64_t due_ms = 0);
// Moves / animates such a copy (network thread): a still sample where the
// enemy stands (built on the other player's last Move) or one of its
// StartActionReq / RotateActorReq, as the Acks a server would relay.
void puppet_enemy_move(uint32_t copy_key, uint64_t ts, const proto::Vec3& pos, const proto::Quat& rot,
                       int64_t ts_shift_ms, uint64_t delay_ms);
void puppet_enemy_action(uint16_t req_op, const std::vector<uint8_t>& req, int64_t ts_shift_ms,
                         uint64_t delay_ms);
// Removes one actor this side loaded (RemoveActorAck). Any thread.
void puppet_remove_actor(uint32_t key);

// Dev tests: queue one server->client packet for the client, now (any thread).
void puppet_inject_s2c(uint16_t op, const std::vector<uint8_t>& payload, uint64_t delay_ms = 0);
// Several packets, in this order and due together, so the client normally
// gets them in one OnRecvPacket pass like a real server batch.
void puppet_inject_s2c_batch(const std::vector<std::pair<uint16_t, std::vector<uint8_t>>>& packets);
// The game dropped the copy by itself (our loading screen, area change):
// forget it without sending a removal, so it can be loaded again.
void puppet_forget();
// Where the puppet is drawn right now (read from game memory); nullopt if
// it is not spawned or not loaded yet.
std::optional<proto::Vec3> puppet_position();
// Where the other player says they are; nullopt when that is older than 1.5 s. Not the same place while they ride:
// their copy then stays behind. It comes from their PC. Network thread.
std::optional<proto::Vec3> puppet_remote_position();
// puppet_position(), but nullopt while the copy is not where they are (it stays behind while they ride).
std::optional<proto::Vec3> puppet_position_with_them();

// The other player as a pin on our map (world map, and the minimap when
// near): the client half of the game's own pin markers, never told to our
// server, so never saved. `owner` is our own player key; nullopt removes the
// pin; `replace` removes the previous one first (needed to move it). Any thread.
void puppet_map_pin(uint32_t owner, const std::optional<proto::Vec3>& pos, bool replace = false);
// Shape (0-13) and colour (0-14) of that pin; out-of-range values are ignored.
void puppet_map_pin_style(uint8_t shape, uint8_t colour);
// Quick chat ping (0.5.69): a second pin (its own id) where the other player pinged; nullopt removes it.
void puppet_ping_pin(uint32_t owner, const std::optional<proto::Vec3>& pos);

// Replays one event on the puppet.
//   ts_shift_ms: added to the event's timestamps to express them on THIS
//                game's clock, plus the playout delay;
//   delay_ms:    how long to hold the event before injecting it.
// Mirror: both are the mirror delay (same clock). Co-op: shift = estimated
// clock offset + delay.
void puppet_event(const proto::GameEvent& ev, int64_t ts_shift_ms, uint64_t delay_ms);
// 0.5.53: keep the other player's latest StartAction even while their copy does not exist yet (CoopLink drops
// events until then); puppet_spawn loads the copy together with it.
void puppet_note_pre_action(const proto::GameEvent& ev);
// [coop] other_characters: true while puppet_spawn would load this character with no action. Try again later.
bool puppet_waits_for_action(const proto::SpawnInfo& info);
// What an enemy's copy is kept from so far: riding actions and both idles, which every standing NPC plays too.
bool puppet_is_ride_action(uint32_t action);

// Session thread, on every state of the other player: where they are in the
// world (their own player reader), the copy's position when a Move's is only
// relative to something we cannot use (their horse on game 3850).
void puppet_note_remote_position(const proto::Vec3& pos);

// Event thread, regularly: logs.
void puppet_tick();

// The client's NetworkThread (deliver_ours in troc_sniffer.cpp): next packet that is due.
// Never blocks (gives up if the queue is busy).
// While nothing is taken (the world loading): overdue movement goes anyway.
void puppet_drop_stale_movement();
bool puppet_take_injection(std::vector<uint8_t>& out);

// Lets the puppet follow its network position during free wall climbs
// (hooks PointClimb::Enter; only the puppet is affected). Call once.
bool puppet_install_climb_fix();

// Crash guards for network-created copies whose action layers have a chart
// but nothing playing yet (INFORME-CABALLO-CRASH.md). Call once; idempotent.
bool puppet_install_layer_guards();
// Those guards for an empty action record and an action start are all in: without them a copy of a townsperson can take
// the game down (31 Dec). Any thread.
bool puppet_villager_guards();

// Sideways offset of the puppet (world X, metres); 0 = the sender's exact path.
void puppet_set_offset(float metres);
float puppet_offset_m();

// Sniffer writer thread, every server->client packet: which scene objects
// (trees) are loaded as gimmicks here, for the other player's tree hook.
void puppet_observe_s2c(const uint8_t* packet, size_t size);
// [dev] rope_piece_lookup: the other player's tree hook names our client's
// piece of that tree (found by its scene id) so the rope has a body to pull.
void puppet_set_rope_lookup(bool on);
// The mid-hook in the actor update, after the world exists: bow aim (always), and with [dev] rope_bend the tree
// the other player's copy pulls bends here too (the game's SetBend). True when the bend is on.
bool puppet_install_rope_bend();
void puppet_want_rope_bend(bool on);
// Bow aim, radians against the character's facing: ours as the game last had it (nullopt until read), and theirs,
// written onto their copy.
struct AimAngles {
    float yaw = 0, pitch = 0;
};
std::optional<AimAngles> puppet_own_aim();
void puppet_aim(AimAngles aim);

// Load and drive the sender's horse too, with the mount/dismount fixes
// ([coop] horse=1; experimental, off by default). Call before
// puppet_install_climb_fix.
void puppet_set_horse_enabled(bool on);
// [coop] ride_fix, a trial (off): no dismount reload while they are still in the saddle, and after a reload their
// horse comes back with its last action instead of waiting for the next one.
void puppet_set_ride_fix(bool on);
// Their character came anew (another load or save; horse keys repeat): nothing kept of their horse. A reload from
// what we already have keeps it. Network thread.
void puppet_forget_their_horse();
// [coop] show_pet (default off, never tried in the game): load and drive a copy of the sender's pet.
void puppet_set_pet_enabled(bool on);
// [coop] other_characters (default off, never tried in the game): also load a sender who plays another character.
void puppet_set_other_characters(bool on);
// The sender's pet as it arrived (nullopt: none). It comes and goes with their character.
void puppet_pet(std::optional<proto::PetInfo> info);
// [coop] ride_follow (default on): see watch_ride_follow in remote_puppet.cpp.
void puppet_set_ride_follow(bool on);
// Our own horse's StartActionReq (capture thread): its lower-layer action may
// be the one the other player's horse copy is missing.
void puppet_note_own_horse_action(const std::vector<uint8_t>& req);
// Apply the sender's equipment changes ([coop] equip=1; experimental).
void puppet_set_equip_enabled(bool on);
// [coop] show_bag (default off, never tried in the game): the thing docked on the sender comes off the copy and goes
// back (common/bag_dock.h). `relay` is [u16 op][payload] as it came; the reset goes with a new load of theirs.
void puppet_set_bag_enabled(bool on);
void puppet_bag(const std::vector<uint8_t>& relay, uint64_t delay_ms);
void puppet_bag_reset();

}  // namespace cdmp::net
