#pragma once
// Phase 5 on the GUEST (docs/research/fase5-suprimir-enemigos-invitado.md):
// while we are within 150 m of the host, our own world's hostile enemies
// there ("natives") are hidden and the host's copies of its enemies stand in
// for them; beyond 250 m they come back. Only our client is touched, never
// our server: for it those natives stay alive and still where they were.
//   - New loads of zone natives (ActorLoadDataAck) are not delivered to the
//     client but held (the sniffer's hook skips ClientNet::OnRecvPacket).
//   - Natives already loaded, at rest, are swept: a RemoveActorAck (reason 25,
//     the server's own "far away") per camp group, their load held.
//   - When the zone goes off, the held loads the server still has are given
//     back (whole groups, in arrival order, where they stood), at most 10
//     loads a second; one that does not log in within 5 s is removed again.
// Which natives: the shared predicate (common/enemy_load.h), the same the
// host relays with. Nothing is hidden until the host confirms (EnemyZone)
// that it relays every one of them. The state machine is common/enemy_zone.h. And
// not before a copy of that camp is here (or, for 10 minutes, one died there): until then ours stay
// (enemy_twin::camp_here).
//
// And one by one, in the zone or not (common/enemy_twin.h): while a copy of the
// host's is here, our own enemy of the same spawn is hidden the same way, or
// we would see it twice. Unless the zone hides it, it comes back when the copy
// goes, and 5 s after the copy died if it is still alive. Only with suppress=1
// (not in a dry run).
//
// With suppress_people=1 also the townsfolk (common/people.h), by their own book: ours is hidden while the host's copy
// stands for it, never by the zone, and one the host does not have stays; it stays while we talk to it or it plays in a
// scene of ours; who died as a copy stays gone while we are together. Talking to a copy talks to the one of ours behind
// it (suppress_talk_c2s, suppress_talk_s2c): only our own server answers, and only about ours.
// Nothing above changes for enemies.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "common/people.h"
#include "common/protocol.h"

namespace cdmp::net {

enum class SuppressMode : uint8_t { Off, DryRun, On };

struct SuppressSettings {
    SuppressMode mode = SuppressMode::DryRun;  // [coop] suppress = 0 | dry | 1
    bool people = false;                       // suppress_people: ask for the townsfolk too
    float radius_m = 150.0f;                   // suppress_radius_m
    float off_m = 250.0f;                      // suppress_off_m
    bool restore = true;                       // suppress_restore: give our natives back when nothing hides them
    bool restore_state = true;                 // suppress_restore_state: with the server's messages about them
    uint32_t wait_fight_s = 60;                // suppress_wait_fight_s
    uint32_t respawn_grace_s = 60;             // suppress_respawn_grace_s (0: a respawn ends the zone)
    bool node_events = false;                  // suppress_node_events: node and faction events too
    bool lab = false;                          // suppress_lab: Ctrl+Home zone around you, no host, no relay
    float lab_radius_m = 60.0f;                // suppress_lab_radius_m
    bool english = true;                       // [overlay] language: the panel's line
};
// Late init, before co-op starts; only on the guest.
void suppress_configure(const SuppressSettings& settings);
SuppressMode suppress_mode();

// ---- game network thread, troc_sniffer's ClientNet::OnRecvPacket hook
// A real server packet (not one of our injections): true = do not deliver
// it (a zone native's load, now held). Never blocks; when in doubt, delivers.
bool suppress_filter_s2c(const uint8_t* packet, uint16_t size);
// One of our injections about to be delivered: false = skip it (a held load
// given back whose key the server removed in the meantime).
bool suppress_allow_injection(const uint8_t* packet, size_t size);

// A real packet of the conversation with a townsperson's copy, changed in place (people::rename_talk): going out, the
// copy's key becomes our own hidden one's; coming in, back. Any thread of the game's; never blocks.
void suppress_talk_c2s(uint8_t* packet, size_t size);
void suppress_talk_s2c(uint8_t* packet, size_t size);
// We are talking to (or have just greeted) this townsperson's copy: it should stay put (people::TalkHold). Any thread.
bool suppress_talk_holds(uint32_t copy);

// ---- sniffer writer thread: what the client sees and does
void suppress_observe_s2c(const uint8_t* packet, size_t size);
void suppress_observe_c2s(const uint8_t* packet, size_t size);

// ---- co-op network thread
struct ZoneInput {
    bool linked = false;    // connected to a partner and the game ready
    bool in_world = false;  // our player is in the world
    bool echo = false;      // the partner is cdmp_peer (this PC talking to itself)
    std::optional<proto::Vec3> host;  // the host where it really is (where it says it is, else its copy here minus the offset)
    std::optional<proto::Vec3> me;
    bool host_dead = false;  // the host's PlayerState: 0 HP
};
// Every co-op update: the zone, the sweep (1 Hz), the giving back (10/s).
// Returns an EnemyZone request for the host when one is due.
std::optional<proto::EnemyZoneMsg> suppress_tick(const ZoneInput& in);
// The host's answer to our request (already decoded and validated).
void suppress_on_answer(const proto::EnemyZoneMsg& answer);
// Partner gone or changed, co-op off: the zone ends (our natives back if `restore`).
// Returns the EnemyZone{off} to send, if the host had been told.
std::optional<proto::EnemyZoneMsg> suppress_stop(bool restore);
// The host's copies, from enemy_relay.
void suppress_copy_told(uint32_t copy, uint64_t identity, bool townsperson);  // RelKind::EnemyTwin, its key already checked
void suppress_copy_coming(uint32_t copy, std::span<const uint8_t> load);      // its load came
bool suppress_is_person_copy(uint32_t copy);                              // the calls below know by it
void suppress_on_people(const people::List& list);                        // RelKind::People
void suppress_copy_shown(uint32_t copy, std::span<const uint8_t> load);  // the game has it
void suppress_copy_died(uint32_t copy, std::span<const uint8_t> load = {});  // load: of one still waiting
void suppress_copy_gone(uint32_t copy, bool for_good);  // not in our client; for good: the host removed it
void suppress_copies_reset();
// Whether the game put a copy where the host has that enemy. More that it did not than that it did: the hiding
// stops until the next connection, or we would have neither our enemies nor the host's (CopyTrust).
void suppress_copy_placed(bool placed);
// The host has this enemy and we do not see its copy: our own one of the same spawn comes back, also in the zone,
// until a copy stands in for it after all. False: we have none like it. `load`: the copy's, as the host sent it.
bool suppress_ours_back(uint32_t copy, std::span<const uint8_t> load);
// Our own quest's enemy of the same spawn is here and quests are not shared: hiding it would block our quest, so
// this copy must not be shown.
bool suppress_own_stays(uint32_t copy, std::span<const uint8_t> load);

// Any thread.
bool suppress_zone_on();               // hiding our natives right now (not in a dry run)
bool suppress_is_hidden(uint32_t key);  // one of our natives held out of the client
size_t suppress_hidden_count();         // how many of them there are
std::string suppress_hud_text();        // a line for the overlay ("" = none)

// Our own enemy that a copy of the host's stands in for (the same spawn): hidden while that copy
// is loaded, alive in our server meanwhile. Once the copy dies it stays hidden 5 s more, so it can
// be killed for the rewards (loot_twin). Any thread; nullopt = we have none.
struct HiddenTwin {
    uint32_t key = 0;
    bool from_stage = false;  // a quest stage's, not one of the open world
};
std::optional<HiddenTwin> suppress_twin_of(uint32_t copy);
// One of ours with this spawn is in the game now (it then holds the spawn's schedule slot).
bool suppress_own_loaded(uint64_t identity);
// The running stage that our load of this spawn names (enemy_load::stage_number), in the game or hidden. 0: none.
uint32_t suppress_own_stage(uint64_t identity);

}  // namespace cdmp::net
