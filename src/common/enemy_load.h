#pragma once
// Reading an NPC's ActorLoadDataAck payload (u16 len | one record), and the
// enemy-zone predicate of phase 5 (fase5-suprimir-enemigos-invitado.md §3.2):
// which of a world's enemies the HOST relays as copies inside the zone and,
// exactly the same ones, which the GUEST hides there. It lives here, once,
// so both sides use the same function (the "golden rule": if the host relays
// less than the guest hides, the guest sees empty camps; more, duplicates).
//
// Offsets of the payload (build 1.0.0.2976): +2 u8 type | +3 u32 key |
// +7 u32 owner | +0x14 control user | +0x18 variant | +0x1C faction |
// +0x20 u32 n + UTF-16 name | ... T0 (first Transform, after the signature
// 0C 00 | 8 x 00 | FF x 4 and 1 to 3 u32) ... | last Transform: position (12 B) and
// rotation (16 B) right before the scale (1, 1, 1) and FF x 8 | ... |
// Hierarchy u16 m + m keys | u32 parent (actor+0xAC) | u16 n + n child keys
// (actor+0xB0).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "common/protocol.h"

namespace cdmp::enemy_load {

// The fixed header of a one-record load; nullopt if `load` is not exactly one
// record of at least 0x40 bytes.
struct Head {
    uint8_t type = 0;  // 3 person, 4 named character, 5 mount, 6 animal, 7 object
    uint32_t key = 0, owner = 0, variant = 0, faction = 0;
};
std::optional<Head> read_head(std::span<const uint8_t> load);

// Visible name (+0x20), printable ASCII, at most 40 characters.
std::string name(std::span<const uint8_t> load);

// The load's last Transform: where the actor is placed.
struct Transform {
    size_t at = 0;  // offset of the position
    proto::Vec3 pos;
    proto::Quat rot;
};
std::optional<Transform> last_transform(std::span<const uint8_t> load);

// Read from the end with its own counters: u16 n | n keys ends the record
// (up to kMaxTailPad bytes after it are allowed: 1.0.0.3840 added some), the
// parent before it, and the Hierarchy u16 m | m keys before that.
inline constexpr size_t kMaxTailPad = 8;
struct Tail {
    size_t ac = 0;  // offset of actor+0xAC (parent)
    uint32_t parent = 0;
    std::vector<uint32_t> children;   // actor+0xB0 (a camp leader's members)
    std::vector<uint32_t> hierarchy;  // Hierarchy children, just before
    size_t pad = 0;                   // bytes after the children list
};
std::optional<Tail> parse_tail(std::span<const uint8_t> load);
// The same with no bytes allowed after the children list.
std::optional<Tail> parse_tail_at(std::span<const uint8_t> load);
// Cuts the actors in `gone` (dead or removed) out of the tail: a leader's members, or a member's leader. A camp
// logs in whole or not at all (copias-grupo-invisibles.md §2.2), so one given back must not name them. True if
// the load changed.
bool cut_ties(std::vector<uint8_t>& load, const std::set<uint32_t>& gone);

// Where the enemy spawns from (ids-enemigos-verificacion.md §2), relative to
// its first Transform T0: a schedule (hash + element id), a sequence (hash +
// id), a faction camp node (node + slot) or nothing (road bandits).
enum class OriginKind : char { Unknown = '?', Schedule = 'S', Sequence = 'Q', FactionNode = 'F', None = '-' };
struct Origin {
    OriginKind kind = OriginKind::Unknown;  // Unknown: T0 not found
    uint32_t id = 0;   // schedule / sequence hash, or faction node
    uint32_t sub = 0;  // element id, sequence id or camp slot
};
Origin origin(std::span<const uint8_t> load);
// A schedule's person sits and works by the clips its schedule slot hands it (exe 4090: vf13 0xB92980 of
// ClientSequencerPlayDataActorComponent). Its load names the running stage (hash, element, stage number) twice, and
// the sender cuts the first two. The number counts in each game on its own (31 Dec: one quest stage was 356 at the
// host's, 347 at the guest's), so only a load of our own game names our stage.
// stage_number: the one a schedule's load names, 0: none.
uint32_t stage_number(std::span<const uint8_t> load);
// Puts the hash and element of `identity` and our `stage` number in both places of a load the sender cut. Returns
// the sender's number; 0, load unchanged: no schedule's identity, not such a load, or its second place not found.
// shortcut: an element id over 24 bits would read wrong (spawn_identity overlaps it with the hash); seen: 0 to 484.
uint32_t restore_schedule(std::vector<uint8_t>& load, uint64_t identity, uint32_t stage);
// Where these fields are in the load (they moved with the builds); nullopt: no T0. The schedule is at t0 + 42 in all.
struct OriginAt {
    size_t t0 = 0;
    size_t node = 0;   // u32 faction node | u16 slot. 0: not found
    size_t stage = 0;  // u32 hash | u32 id | u32 serial of the sequence. 0: not found
};
std::optional<OriginAt> origin_at(std::span<const uint8_t> load);
// The party (a camp's group) that an enemy's load puts it in; nullopt: none.
struct PartyBlock {
    size_t start = 0, end = 0;
    uint64_t number = 0;
    size_t members = 0, followers = 0;
};
std::optional<PartyBlock> find_party(std::span<const uint8_t> load, uint32_t own);
// The party block of one that is in none, byte for byte: no group, no members, index -1.
const std::vector<uint8_t>& solo_party();

// Removes the list of gimmicks docked on an enemy (an item in its hand). Returns how many went, 0 if it has none,
// -1 if they cannot be removed whole (then the load must not be sent). `removed` gets their keys.
int strip_docked(std::vector<uint8_t>& load, std::vector<uint32_t>* removed = nullptr);
// T0 in the builds before 4090, for who reads the stage at T0 + 1043; 4090 has it elsewhere (origin_at).
std::optional<size_t> t0_offset(std::span<const uint8_t> load);

// Horizontal distance (the zone is a disk: x, z).
float flat_distance(const proto::Vec3& a, const proto::Vec3& b);

// ---- the predicate
struct ZoneRules {
    bool caution = false;  // also node and faction event sequences ([coop] suppress_node_events)
    // Hostile factions learnt in this session (the host's, shared through
    // EnemyZone), on top of the static table.
    std::span<const uint32_t> learnt_factions;
};
enum class Verdict : uint8_t {
    No,            // never hidden nor relayed by zone
    Yes,           // a zone enemy (still to be checked against the zone disk)
    FollowParent,  // a camp member: hidden / relayed exactly when its leader is
};
struct Check {
    Verdict verdict = Verdict::No;
    uint32_t parent = 0;           // for FollowParent
    const char* why = "";          // why not, for the logs
};
// Everything is read from the load, nothing from game memory:
//   one record, type 3 (a person: never 4 named, 5 mount, 6 animal, 7 object),
//   owner 0 (no mercenary or pet), a key of the game's world (not our copies),
//   a hostile faction (table or learnt), not a Boss / MiddleBoss / Unique
//   variant, an allowed origin (schedule or sequence in the allowed list, or
//   caution with the switch; a faction node; none), no Hierarchy children.
//   With a parent: FollowParent (the parent decides; one that is a mount or a
//   tower is not a zone enemy, so riders never are).
Check zone_check(std::span<const uint8_t> load, const ZoneRules& rules);

// Lookups in the build-2976 tables (enemy_tables_2976.h).
bool is_table_hostile_faction(uint32_t faction);
bool is_excluded_variant(uint32_t variant);
// Whether one of a faction that hits us makes all of it hostile for the session: only a faction newer than the tables.
// They know which of the others are not (a town's guards after a crime); who fights us goes to the guest all the same.
bool may_learn_faction(uint32_t faction);
// 1 allowed, 2 caution, 0 neither (quests, bosses, contents...: never).
int origin_class(uint32_t hash);
// Spawned by a stage (a quest, a boss fight), not by the open world: a sequence or a schedule that is not one of its
// own (a quest has both: cd_seq_quest_crowman_boss_4000_dlc and ..._4000_schedule_dlc, ids-enemigos-verificacion.md).
bool from_quest_stage(std::span<const uint8_t> load);
// Who fights beside us is an enemy, not an ally or a guard on our side, who is in battle too. `at_us`: it aimed at or
// struck one of us.
bool is_enemy(const Head& head, bool at_us);
// In a fight with one of us, by what it did lately: a blow or battle state (`engaged`), or it turned on one of us
// (`aimed`) and the tables know its faction as an enemy's. A townsman or a town's guard who only looks is not.
bool fights_us(uint32_t faction, bool engaged, bool aimed);

// May the host's enemy go to the guest as a copy (both sides ask)? A person; a boss, also as a named character
// (type 4), only while both share quests and bosses. Never a mount, animal, object or vehicle (a dragon is type 5).
bool may_be_copied(const Head& head, bool shared);

// The spawn an enemy comes from, the same in both worlds (ids-enemigos-verificacion.md §4): the origin's kind (top
// byte), id and element, without the variant, which each world draws anew at a camp slot. With no origin, the
// variant and the 10 m cell. Several enemies can share one: enemy_twin.h also looks at where they stand.
uint64_t spawn_identity(std::span<const uint8_t> load);
inline OriginKind identity_kind(uint64_t identity) { return static_cast<OriginKind>(identity >> 56); }

// 0.5.96: mounted enemies. Their copy has no mount here, and a riding action on it makes the game read the
// missing mount (exe+0xBDC6F4), so before they were refused for good (64 refused on 12-12, 4 players).
// `rides[i]`: action i of the copy's kept list (oldest first) rides. Wait = its newest one rides: it waits,
// with no action, for its next one on foot. Load = load it; `keep` says which (older riding ones go).
enum class RideFilter { Load, Wait };
// The riding ids alone do not tell: 0x26107D3C is wait_default, what every calm enemy on foot plays too, and taken for
// riding it kept all of them from ever being loaded. A rider's action hangs from something (`parent`, 0 or all-FF =
// nothing) that is not one of us nor another enemy (`person`: held, or in a fight).
inline bool is_riding(bool riding_id, uint32_t parent, bool person) {
    return riding_id && parent != 0 && parent != 0xFFFFFFFFu && !person;
}
inline RideFilter ride_filter(const std::vector<bool>& rides, std::vector<bool>& keep) {
    keep.assign(rides.size(), true);
    if (!rides.empty() && rides.back()) return RideFilter::Wait;
    for (size_t i = 0; i < rides.size(); ++i) keep[i] = !rides[i];
    return RideFilter::Load;
}

}  // namespace cdmp::enemy_load
