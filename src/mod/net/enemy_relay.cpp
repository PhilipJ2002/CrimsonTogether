#include "mod/net/enemy_relay.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <string>

#include "common/copy_place.h"
#include "common/enemy_copy_move.h"
#include "common/enemy_load.h"
#include "common/enemy_pos.h"
#include "common/enemy_twin.h"
#include "common/enemy_zone.h"
#include "common/fx_state.h"
#include "common/hit_batch.h"
#include "common/keys.h"
#include "common/load_records.h"
#include "common/people.h"
#include "common/person_log.h"
#include "mod/game/actor_lookup.h"
#include "mod/game/game_clock.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/boss_share.h"
#include "mod/net/local_capture.h"
#include "mod/net/loot_twin.h"
#include "mod/net/native_suppress.h"
#include "mod/net/puppet_minimap.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/horse_diag.h"
#include "mod/net/share_state.h"
#include "mod/net/troc_sniffer.h"

namespace cdmp::net {
namespace off = game::build_4090;
namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint16_t kOpActorLoadDataAck = 2005;
constexpr uint16_t kOpRemoveActorAck = 2514;
constexpr uint16_t kOpStartActionReq = 2210;
constexpr uint16_t kOpRotateActorReq = 2660;
constexpr uint16_t kOpChangeBattleStateReq = 2784;  // 5 B: u32 actor | u8 state (0 = out of combat)
constexpr uint16_t kOpDoFrameEventReq = 2606;       // u8 4 | u32 attacker | ... head ... | target entries
// DoFrameEventReq head before the target entries: 0x203 B on 2976, 0x20A on
// 3840 (troc_layout.py: 944 -> 981 B with no entries).
constexpr size_t kFrameEventHead = 0x20A;
constexpr uint16_t kOpCurrentTargetChangeReq = 3142;  // u32 actor | u32 target | u64 seq | u8 | u8 reason
constexpr uint64_t kEngagedMs = 20000;
// An enemy that aimed at or struck one of us this long ago still counts as
// hostile: one locked on us sends no new CurrentTargetChangeReq, and its
// blows may all miss.
constexpr uint64_t kAimedMs = 120000;
// Server->client messages about an enemy (key at +0), relayed for its copy
// (enemigos-del-anfitrion.md §3.1): HP and death reliably, hit reactions not.
constexpr uint16_t kOpVaryHPAck = 2352;               // 92 B; +0x40 per-actor sequence, kept
constexpr uint16_t kOpNotifyHandleDeadAck = 2664;     // 19 B: dead | killer | reason
// What a server sends once a corpse is emptied (botin-invitado.md §1): a dead
// copy offered the loot prompt, but our server has no such actor and gave
// nothing (two-PC test, 6 Oct). Sent for it ~1 s after its death.
constexpr uint16_t kOpLootDropCharacterRewardListAck = 2345;  // u8 4 | u32 dead | n x 37 B
constexpr uint16_t kOpRemoveLootableAck = 2898;               // u32 dead | u32 player
constexpr uint64_t kNoLootAfterMs = 1000;
constexpr uint16_t kOpAttackTargetAck = 2692;         // hit effect on the target at +0
constexpr uint16_t kOpApplyActionRestrictionAck = 2147;
constexpr size_t kRotateActorReqSize = 176;
constexpr uint64_t kPosIntervalMs = 66;  // ~15 Hz
constexpr uint64_t kPosKeepAliveMs = 900;  // the remote buffer wants a sample every <= 1 s
constexpr size_t kStartActionReqSize = off::kActionSize;  // layout: game/offsets.h
constexpr uint32_t kPuppetUser = 0x9010F001;
constexpr uint32_t kPuppetPlayer = 0xA010F001;
constexpr float kPickRadius = 40.0f;

uint32_t u32_at(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

void replace_all(Bytes& v, uint32_t from, uint32_t to) {
    if (!from || from == to) return;
    for (size_t i = 0; i + 4 <= v.size(); ++i) {
        if (u32_at(v.data() + i) == from) {
            std::memcpy(v.data() + i, &to, 4);
            i += 3;
        }
    }
}

// ---- sending side
std::mutex g_mutex;
std::map<uint32_t, Bytes> g_loads;    // world NPC key -> its ActorLoadDataAck payload
// world NPC key -> its last StartActionReqs, oldest first (up to kKeptActions):
// an enemy with two action layers needs one for each (live test: a copy with
// only its layer-0 action crashed on layer 1).
constexpr size_t kKeptActions = 4;
std::map<uint32_t, std::deque<Bytes>> g_actions;
std::map<uint32_t, uint32_t> g_sent;  // world NPC key -> copy key we announced
std::set<uint32_t> g_people_sent;     // of them, townsfolk (people_tick): counted apart from the enemies
Bytes g_people_told;                  // the last RelKind::People sent; empty: none to this zone
// What the guest asked for (the zone of phase 5, below).
struct PartnerZone {
    bool on = false, dry = false, caution = false;
    float radius = 150.0f;
    uint32_t seq = 0;
    bool people = false;  // the guest asks for townsfolk too ([coop] suppress_people)
};
PartnerZone g_partner_zone;  // under g_mutex
// World NPC key -> when it last showed it is fighting: battle state != 0, a
// blow at our player or the other player's copy, or a blow from our player.
// "Aimed" alone is not enough: 4,138 fleeing animals aim at the player, and
// 133 of 135 hostile humans but 1 of 26,654 animals enter battle state
// (pendiente-jinetes-animales.md §1.3).
std::map<uint32_t, uint64_t> g_engaged;
// World NPC key -> when it last aimed at (CurrentTargetChangeReq) or struck at
// our player or the other player's copy: with a faction, a
// hostile one (enemy_hostile_in_combat).
std::map<uint32_t, uint64_t> g_at_us;
// World NPCs spawned by a schedule (their copy goes without it, so a pose
// action of that schedule plays no animation: A-pose until the fight,
// copias-enemigos-faltan-pose-minimapa.md §3). Their copies stand in
// wait_default instead while they are not fighting.
std::set<uint32_t> g_schedule_spawned;
uint64_t g_schedule_actions_calmed = 0;  // schedule-only actions made wait_default (under g_mutex)
// Copy keys whose copy holds its schedule's clips at the other player's (RelKind::CopyPose): their sit and work
// actions go as they are.
// shortcut: an action whose clip is not the schedule slot's (a free bench) would show an A-pose there.
std::set<uint32_t> g_posing;
std::map<uint32_t, uint32_t> g_pose_of;  // its schedule pose action (the first that follows none, before a fight)
constexpr uint32_t kActionWaitDefault = 0x26107D3C;
std::set<uint32_t> g_refused;          // could not be copied safely (riders...): not retried
// World NPCs that died, until their corpse goes (15-75 s): one is not sent any more, for its copy would stand there
// alive and nobody could kill it (its death was told before it).
std::set<uint32_t> g_corpses;
// Members of a camp of zone enemies whose leader is gone (it died): still zone enemies, for the guest hides its own
// camp whole and would see nobody there.
std::set<uint32_t> g_led;
uint32_t g_next_net_id = 1;                    // copy key = kEnemyCopyBase + net id, 1..kMaxNetId
constexpr uint32_t kMaxNetId = kEnemyCopyMaxNetId;  // index 0xFEFFF: below the client's 0xFFFFE/F sentinels
constexpr uint64_t kNetIdQuarantineMs = 10000;  // a removed copy's id is not reused for 10 s
std::map<uint32_t, uint64_t> g_retired;         // net id -> when its copy was removed
std::deque<std::pair<proto::RelKind, Bytes>> g_outgoing;
// A new partner: what a tick read before the reset must not send (7 Oct: 24
// copies sent 79 ms after the link went, to the next partner).
uint32_t g_partner_epoch = 0;  // under g_mutex
std::map<uint32_t, Bytes> g_last_hp;  // world NPC key -> its last VaryHPAck payload
// Every actor of our world we saw loaded (any record of any ActorLoadDataAck)
// and its record type: a copy must not name any of them.
std::map<uint32_t, uint8_t> g_known;
std::deque<proto::GameEvent> g_out_events;  // actions of copied enemies
struct Sampled {
    proto::Vec3 pos{};
    uint64_t ms = 0;
    bool flip = false;
    bool has = false;
    int jumps_logged = 0;
};
constexpr float kMaxSpeed = 30.0f;  // m/s; faster is a bogus read (see below)

// The parent (u32 key) in an enemy's last StartActionReq (off::kActionParent):
// during a finisher the enemy hangs from the player who does it.
uint32_t last_action_parent(uint32_t key) {
    std::lock_guard lock(g_mutex);
    auto a = g_actions.find(key);
    if (a == g_actions.end() || a->second.empty() || a->second.back().size() < off::kActionParent + 4) return 0;
    return u32_at(a->second.back().data() + off::kActionParent);
}
std::map<uint32_t, Sampled> g_sampled;  // world NPC key -> last position sent (network thread)
uint64_t g_last_sample_ms = 0;

// Our world's keys as the receiver must see them: the enemy becomes its
// copy, we become the receiver's copy of us, and the receiver's copy here
// (0xA010F001, the receiver itself) becomes kSelfMarker, which the receiver
// turns into its own player key. Without that swap, an enemy fighting the
// other player's copy here would fight OUR copy over there
// (pendiente-proyectiles.md §4.3).
void translate(Bytes& v, uint32_t key, uint32_t copy) {
    replace_all(v, kPuppetPlayer, proto::kSelfMarker);
    replace_all(v, key, copy);
    replace_all(v, capture_own_user_key(), kPuppetUser);
    replace_all(v, capture_own_player_key(), kPuppetPlayer);
}

// ---- receiving side (network thread only)
// The sender's kSelfMarker means us. False if our own key is not known yet.
bool untranslate(Bytes& v) {
    const uint32_t own = capture_own_player_key();
    if (!own) return false;
    replace_all(v, proto::kSelfMarker, own);
    return true;
}

// Sizes of the server->client and client->server messages we take from the
// other side and hand to the game (pendiente-robustez.md §4.2).
bool valid_size(uint16_t op, size_t n) {
    switch (op) {
        case kOpStartActionReq: return n == kStartActionReqSize;
        case kOpRotateActorReq: return n == kRotateActorReqSize;
        case kOpAttackTargetAck: return n >= 0xA0 && n <= 0x400;
        case kOpApplyActionRestrictionAck: return n == off::kAarSize;  // 69 on 3840 [77]
        case fx::kOpApplyBuff: return n == hit_batch::kBuffSize;       // knock buffs only (inject_knock)
        case kOpVaryHPAck: return n == 92;
        case kOpNotifyHandleDeadAck: return n == 19;
        default: return false;
    }
}

std::atomic<bool> g_receive_enabled{false};
std::atomic<bool> g_relay_knocks{false};  // [coop] relay_knocks
// A copy waiting for its turn to be loaded (enemy_tick), with the state
// messages about it that came meanwhile (its HP is sent right behind it).
struct WaitingCopy {
    uint32_t copy = 0;
    Bytes spawn;  // the EnemySpawn message
    Bytes hp, dead;
    uint64_t state_delay_ms = 0;
    std::optional<proto::Vec3> pos;  // its latest EnemyPos while waiting (before: its load's place)
    bool after_us = false;           // it aimed at us: it loads before the others
    uint64_t look_again_ms = 0;      // must_wait() said no: not asked again before this
    bool back = false;               // loaded, and queued to be removed and wait again
    uint64_t idle_since_ms = 0;      // near us, with no action to load with
    bool ours_back = false;          // so long that ours stands there again meanwhile
    uint64_t came_ms = 0;
    const char* held_by = "its turn";  // what it waited for last
    const char* told = nullptr;        // the held_by last logged for a long wait
    uint64_t identity = 0;             // the host's EnemyTwin for it
    bool scheduled = false;            // it went in with its schedule put back ([coop] copy_poses)
    std::string schedule_note;         // for the "clips:" line: what became of its schedule
    uint64_t hid_ours_ms = 0;          // ours of the same was told to go before this one loads
    std::span<const uint8_t> load() const { return std::span(spawn).subspan(8, u32_at(spawn.data() + 4)); }
};
std::map<uint32_t, WaitingCopy> g_copies;   // the copies loaded here, by key
std::mutex g_copies_keys;                   // held to add or remove one, and by enemy_copies_here
std::map<uint32_t, uint32_t> g_copy_variant;  // copy key -> its enemy variant (load +0x18), for loot_twin
std::map<uint32_t, uint64_t> g_report_due;  // copy key -> when to log where it is
std::map<uint32_t, int> g_report_tries;     // copy key -> looks while it was still not placed
std::map<uint32_t, uint64_t> g_told_identity;  // copy key -> its EnemyTwin, until its EnemySpawn comes
bool g_copy_poses = false;                     // [coop] copy_poses

uint64_t now_ms() { return GetTickCount64(); }

struct Seen {
    uint64_t s390 = 0, s394 = 0;
    uint8_t s340 = 0, ts3dc = 0, login = 0;
    uint16_t state = 0;
};

bool read_seen(uintptr_t a, Seen& f) {
    __try {
        f.state = *reinterpret_cast<const uint16_t*>(a + 0x5E);
        f.login = *reinterpret_cast<const uint8_t*>(a + 0xCF);
        const auto comps = *reinterpret_cast<const uintptr_t*>(a + 0x68);
        if (!comps) return true;
        const auto st = *reinterpret_cast<const uintptr_t*>(comps + 0x20);
        if (st) {
            f.s390 = *reinterpret_cast<const uint64_t*>(st + 0x3B8);
            f.s394 = *reinterpret_cast<const uint64_t*>(st + 0x3C0);
            f.s340 = *reinterpret_cast<const uint8_t*>(st + 0x369);
        }
        const auto ts = *reinterpret_cast<const uintptr_t*>(comps + 0x1A0);
        if (ts) f.ts3dc = *reinterpret_cast<const uint8_t*>(ts + 0x3DC);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Logs where the copy is; returns its world position (none if not found).
std::optional<proto::Vec3> report(uint32_t copy) {
    const auto a = game::find_actor(copy);
    if (!a) {
        log::info("Enemy relay: copy 0x{:08X} is NOT in the game's actor list", copy);
        return std::nullopt;
    }
    const auto p = game::actor_world_position(copy);
    const auto me = game::actor_world_position(capture_own_player_key());
    Seen f;
    read_seen(*a, f);
    log::info("Enemy relay: copy 0x{:08X} exists: at ({:.1f}, {:.1f}, {:.1f}), {:.1f} m from you | state +5E 0x{:X} "
              "login +CF {} | Status +390 0x{:X} +394 0x{:X} +340 {} | TS+3DC {} | {}",
              copy, p ? p->x : NAN, p ? p->y : NAN, p ? p->z : NAN,
              p && me ? std::sqrt((p->x - me->x) * (p->x - me->x) + (p->y - me->y) * (p->y - me->y) +
                                  (p->z - me->z) * (p->z - me->z))
                      : NAN,
              f.state, f.login, f.s390, f.s394, f.s340, f.ts3dc, game::transform_sync_diag(copy));
    log::info("Enemy relay: copy 0x{:08X} {}", copy, sniffer_enemy_delivery(copy));
    // Its position buffer, and once in a while the other player's copy's (which
    // moves right) beside it to tell the layout is read right on this build.
    const auto clock = game::client_game_clock_ms();
    log::info("Enemy relay: copy 0x{:08X} {} | game clock {}", copy, game::interp_diag(copy),
              clock ? static_cast<int64_t>(*clock) : -1);
    static uint64_t player_logged = 0;
    if (const uint64_t t = GetTickCount64(); t - player_logged >= 30000 && game::find_actor(kPuppetPlayer)) {
        player_logged = t;
        log::info("Enemy relay: player copy {} | game clock {}", game::interp_diag(kPuppetPlayer),
                  clock ? static_cast<int64_t>(*clock) : -1);
    }
    return p;
}

float distance(const proto::Vec3& a, const proto::Vec3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

std::optional<proto::Vec3> my_position() {
    const uint32_t own = capture_own_player_key();
    return own ? game::actor_world_position(own) : std::nullopt;
}

// The townsperson's copy we talk to (native_suppress.h) stays where it was and looks at us. Network thread.
struct Stay {
    uint32_t copy = 0;
    proto::Vec3 at{};
    std::vector<uint8_t> action;  // their last one left out meanwhile, played when the talk is over
    bool flip = false;
} g_stay;

// The staying one goes on, with the action left out.
void stay_end() {
    if (!g_stay.action.empty()) puppet_enemy_start_actions(g_stay.action);
    g_stay = {};
}

// Their sample of `copy`: changed to our staying one while we talk to it.
void stay_for_talk(uint32_t copy, proto::Vec3& at, proto::Quat& turn) {
    const bool was = g_stay.copy == copy;
    const auto me = suppress_talk_holds(copy) ? my_position() : std::nullopt;
    if (me && distance(*me, was ? g_stay.at : at) <= people::kHoldReachM) {
        if (!was) {
            stay_end();  // another one was staying
            g_stay = {copy, at};
            log::info("Talk: the host's copy 0x{:08X} stays and looks at you", copy);
        }
        at = g_stay.at;
        turn = people::facing(at, *me);
        g_stay.flip = !g_stay.flip;  // an identical sample is ignored: 1 mm up or down
        at.y += g_stay.flip ? 0.001f : 0.0f;
    } else if (was) {
        log::info("Talk: the host's copy 0x{:08X} goes on; theirs is {:.1f} m from where it stayed", copy,
                  distance(at, g_stay.at));
        stay_end();
    }
}

// Persons, and bosses while both share them (enemy_load::may_be_copied): type 6
// is every animal down to beetles and dragonflies (the first live test copied those).
struct Candidate {
    uint32_t key;
    bool engaged;  // an enemy fighting one of us (fighting_locked)
    float d;
};
bool fighting_locked(uint32_t key, uint64_t now);  // below

std::vector<Candidate> candidates() {
    std::vector<Candidate> out;
    const auto me = my_position();
    if (!me) return out;
    std::vector<std::pair<uint32_t, bool>> keys;
    const uint64_t now = GetTickCount64();
    {
        std::lock_guard lock(g_mutex);
        for (const auto& [key, load] : g_loads) {
            if (g_sent.count(key) || g_refused.count(key) || g_corpses.count(key)) continue;
            const auto head = enemy_load::read_head(load);
            if (!head || !enemy_load::may_be_copied(*head, story_shared())) continue;
            // Not our allies: a copy of one would hide the guest's own, maybe of its quest.
            keys.emplace_back(key, fighting_locked(key, now) && enemy_load::is_enemy(*head, g_at_us.count(key) != 0));
        }
    }
    for (const auto& [key, engaged] : keys) {
        const auto p = game::actor_world_position(key);
        if (!p) continue;
        const float d = distance(*p, *me);
        if (d < kPickRadius) out.push_back({key, engaged, d});
    }
    return out;
}

// Ctrl+F6: the enemy we just hit, else the nearest one fighting us, else the
// nearest (the first picker preferred any attacker up to 45 m away, so the
// copies showed far from the enemy the player was looking at).
std::optional<uint32_t> pick_manual() {
    const auto list = candidates();
    const uint32_t hit = capture_last_attack_target();
    for (const auto& c : list) {
        if (c.key == hit) return c.key;
    }
    const Candidate* best = nullptr;
    for (const auto& c : list) {
        if (!best || (c.engaged && !best->engaged) || (c.engaged == best->engaged && c.d < best->d)) best = &c;
    }
    return best ? std::optional<uint32_t>(best->key) : std::nullopt;
}

// Every enemy load names where it spawns from (ids-enemigos-verificacion.md
// §2): a schedule (hash + element id), a faction camp slot (node + slot) or a
// sequence (hash + id), all relative to its first Transform T0. The copy goes
// without one, like an ambient spawn. (Not the cause of the invisible
// originals, copias-grupo-invisibles.md §6.7: that is the camp group.)
// The places come from enemy_load (every build's layout, checked by the Transform's shape).
// Its own 2976 search here took 3840's extra u32 for the position: with an
// unrotated enemy (quat w = 1 where it read scale.x) it "found" schedule
// 0x00013F80 and replace_all zeroed scale.z of the load's Transforms.
int strip_spawn_identity(Bytes& load) {
    const auto where = enemy_load::origin_at(load);
    if (!where) return -1;
    const enemy_load::Origin origin = enemy_load::origin(load);
    auto zero = [&](size_t off, size_t n) {
        if (off + n <= load.size()) std::memset(load.data() + off, 0, n);
    };
    switch (origin.kind) {
        case enemy_load::OriginKind::Schedule:
            replace_all(load, origin.id, 0);  // also its copy in the sequence block
            zero(where->t0 + 46, 6);          // element id, instance serial
            return 1;
        case enemy_load::OriginKind::Sequence:
            replace_all(load, origin.id, 0);
            zero(where->stage + 4, 8);
            return 3;
        case enemy_load::OriginKind::FactionNode:
            zero(where->node, 6);  // faction node + slot
            return 2;
        default:
            // A named character always comes from a stage: one we did not find would stay in its copy.
            return load[2] != 3 && !where->stage ? -1 : 0;
    }
}

// ---- a copy must name no actor but itself (copias-grupo-invisibles.md §6)
// A camp enemy's load lists its party (number, leader, members) and, at the
// very end, its parent (+0xAC, the camp leader) and children (+0xB0, a
// leader's members). A copy kept them: a member copy joined the real party
// and never finished logging in; a LEADER copy logged in with the real
// members as its children, which set Status+0x3B8 bit 2 on them (model alpha
// 0) for good: the invisible originals of the live tests. The copy becomes a
// solo enemy instead.

// Our network keys on the receiving side: never a real actor there.
bool is_network_key(uint32_t v) {
    return is_enemy_copy_key(v) || v == kPuppetUser || v == kPuppetPlayer || v == 0xB010F001 || v == 0xB010F002 ||
           v == 0xB010F003 ||
           v == load_records::kPetCopy || v == load_records::kPetCopyParty;
}

// A copy key for a new enemy copy: net ids go round 1..kMaxNetId, skipping
// those in use and those removed less than 10 s ago (their removal may still
// be on its way). 0 if none is free. Caller holds g_mutex.
uint32_t alloc_copy_key_locked() {
    const uint64_t now = GetTickCount64();
    for (uint32_t tries = 0; tries < kMaxNetId; ++tries) {
        const uint32_t id = g_next_net_id;
        g_next_net_id = id >= kMaxNetId ? 1 : id + 1;
        if (auto r = g_retired.find(id); r != g_retired.end()) {
            if (now - r->second < kNetIdQuarantineMs) continue;
            g_retired.erase(r);
        }
        const uint32_t copy = kEnemyCopyBase + id;
        bool used = false;
        for (const auto& [k, c] : g_sent) used = used || c == copy;
        if (used) continue;
        g_posing.erase(copy);  // said of the copy that had this key before
        return copy;
    }
    return 0;
}

// The actor tail (parent +0xAC, children +0xB0, Hierarchy): common/enemy_load.h.
using enemy_load::find_party;
using enemy_load::parse_tail;

// CommonTargetActorComponent vf11: u32 | u32 | u32 n | n x 12 B | u64 | u32 | u32 +0x198
// (the leader's key in a member; its own key in solos and leaders).
int fix_target198(Bytes& pl, uint32_t from, uint32_t to) {
    int fixed = 0;
    for (size_t q = 8; q + 4 <= pl.size(); ++q) {
        if (u32_at(pl.data() + q) != from) continue;
        for (uint32_t e = 0; e < 16; ++e) {
            if (q < 12 + 12 * e + 4 + 8) break;
            if (u32_at(pl.data() + q - 12 - 12 * e - 4) == e) {
                std::memcpy(pl.data() + q, &to, 4);
                ++fixed;
                break;
            }
        }
    }
    return fixed;
}

// Caller holds g_mutex. First known actor key left in `v` (not ours), or 0.
uint32_t residual_key_locked(const Bytes& v, size_t from, uint32_t self, size_t* where = nullptr) {
    for (size_t i = from; i + 4 <= v.size(); ++i) {
        const uint32_t k = u32_at(v.data() + i);
        if (k == self || k == 0 || is_network_key(k)) continue;
        if (g_known.count(k)) {
            if (where) *where = i;
            return k;
        }
    }
    return 0;
}

void dump_load(const char* what, uint32_t copy, const Bytes& load);

// Turns `load` (keys already translated) into a solo enemy named only by
// `copy`. False (with `why`) when it cannot be done safely: then it is not sent.
bool sanitize_load(Bytes& load, uint32_t copy, std::string& why) {
    const auto tail = parse_tail(load);
    if (!tail) {
        why = "its actor tail could not be read";
        return false;
    }
    if (!tail->hierarchy.empty()) {
        why = "it has hierarchy children";
        return false;
    }
    uint8_t parent_type = 0;
    {
        std::lock_guard lock(g_mutex);
        if (auto k = g_known.find(tail->parent); k != g_known.end()) parent_type = k->second;
    }
    if (tail->parent && (parent_type == 5 || parent_type == 7)) {
        // Riders (mount = type 5) and tower shooters (type 7) are not copied
        // yet (pendiente-jinetes-animales.md §6): say which, to count them.
        why = parent_type == 5 ? std::format("it rides mount 0x{:08X} (riders are not copied yet)", tail->parent)
                               : std::format("it stands on gimmick 0x{:08X}, a tower or cart (not copied yet)",
                                             tail->parent);
        return false;
    }
    // 1) tail: parent 0, no children (the bytes a newer build adds after the
    // children list stay as they were)
    const Bytes pad(load.end() - static_cast<ptrdiff_t>(tail->pad), load.end());
    load.resize(tail->ac);
    load.insert(load.end(), 6, 0);
    load.insert(load.end(), pad.begin(), pad.end());
    // 2) party block -> the solo template
    std::string party = "no party";
    if (auto pb = find_party(load, copy)) {
        party = std::format("party 0x{:X} ({} members, {} followers) removed", pb->number, pb->members, pb->followers);
        load.erase(load.begin() + pb->start, load.begin() + pb->end);
        const Bytes& solo = enemy_load::solo_party();
        load.insert(load.begin() + pb->start, solo.begin(), solo.end());
    }
    // 3) Target+0x198 names the leader in a member: its own key instead
    const int target = tail->parent ? fix_target198(load, tail->parent, copy) : 0;
    // 3b) Its docked gimmicks (an item in its hand, a separate "Game Mechanic"
    // load of type 7 socketed on it): 03 04 FF FF FF FF | u32 n | n keys. The
    // copy goes without them; before, such enemies were not copied at all and
    // fought unseen (Blinding Arrow 52666 and 52669, Shadow test 7 Oct).
    const int docked = enemy_load::strip_docked(load);
    if (docked < 0) {
        why = "an item in its hand is written in a form we cannot read";
        return false;
    }
    // 4) record length
    const uint16_t len = static_cast<uint16_t>(load.size() - 2);
    std::memcpy(load.data(), &len, 2);
    // 5) nothing of our world may be left
    size_t at = 0;
    uint32_t left = 0;
    {
        std::lock_guard lock(g_mutex);
        left = residual_key_locked(load, 5, copy, &at);
    }
    if (left) {
        why = std::format("actor 0x{:08X} still named at +{} of \"{}\"", left, at, enemy_load::name(load));
        // Which field that is, is not known (31 Dec: +250 x16, +203, +181), so none is zeroed by offset: it moves with
        // the name's length, and the game's reader (exe 4090 +0x19EED50) has no field starting at +250 for a 12-letter
        // name and empty strings. The name is said, and the first load of each place written, to settle it.
        static std::set<size_t> dumped;  // shortcut: told apart by the offset alone, 4 a session
        if (dumped.size() < 4 && dumped.insert(at).second) dump_load("not copied", copy, load);
        return false;
    }
    why = std::format("parent 0x{:08X} and {} children removed, {}, Target+198 x{}{}", tail->parent,
                      tail->children.size(), party, target,
                      docked ? std::format(", {} docked gimmick(s) removed", docked) : std::string());
    return true;
}

// Caller holds g_mutex. Key fields of a relayed message (§6.5): enemies we
// copied become their copies, our player/user already are translated, and
// any other actor of our world becomes "none" (0, or FF x 8 for u64 parents).
void map_field_locked(Bytes& v, size_t off, bool parent64) {
    if (off + 4 > v.size()) return;
    const uint32_t k = u32_at(v.data() + off);
    if (k == 0 || k == 0xFFFFFFFFu || is_network_key(k)) return;
    if (auto c = g_sent.find(k); c != g_sent.end()) {
        std::memcpy(v.data() + off, &c->second, 4);
        return;
    }
    if (!g_known.count(k)) return;  // not an actor key
    if (parent64 && off + 8 <= v.size()) {
        std::memset(v.data() + off, 0xFF, 8);
    } else {
        std::memset(v.data() + off, 0, 4);
    }
}

// Where a StartActionReq's MoveData begins (enemy_copy_move.h).
constexpr size_t kActionMoveData = off::kActionParent - move_parent::kParent;

// Caller holds g_mutex. A StartActionReq of our world that hangs from a mount (a load of type 5). Its copy has none and
// must not get it (the game read the missing one: exe+0xBDC6F4); only here the action still says so.
bool on_mount_locked(const uint8_t* action) {
    const auto k = g_known.find(u32_at(action + off::kActionParent));
    return k != g_known.end() && k->second == 5;
}

// Caller holds g_mutex. Maps a relayed message (payload, keys translated);
// false if a key of our world is still in it (then it is dropped).
uint64_t g_dropped_messages = 0;
std::map<uint16_t, uint32_t> g_dropped_by_op;
bool map_message_locked(uint16_t op, Bytes& v, uint32_t self) {
    switch (op) {
        case kOpStartActionReq:
            map_field_locked(v, off::kActionParent, true), map_field_locked(v, off::kActionTarget, false);
            break;
        case kOpRotateActorReq: map_field_locked(v, 0x54, true); break;
        case kOpVaryHPAck: map_field_locked(v, 0x54, false); break;
        case kOpNotifyHandleDeadAck: map_field_locked(v, 0x04, false); break;
        case kOpAttackTargetAck:
            map_field_locked(v, 0x04, false), map_field_locked(v, 0xBC, false), map_field_locked(v, 0xCE, false);
            break;
        case kOpApplyActionRestrictionAck: map_field_locked(v, off::kAarSource, false); break;
        case fx::kOpApplyBuff: map_field_locked(v, hit_batch::kBuffSource, false); break;
        default: break;
    }
    size_t at = 0;
    if (const uint32_t left = residual_key_locked(v, 4, self, &at)) {
        // The first of each message too, or one kind's drops hide another's.
        if (g_dropped_messages++ % 50 == 0 || g_dropped_by_op[op] < 6) {
            ++g_dropped_by_op[op];
            log::info("Enemy relay: message {} about 0x{:08X} dropped: actor 0x{:08X} at +{} [{} dropped]", op, self,
                      left, at, g_dropped_messages);
        }
        return false;
    }
    return true;
}

// Actions defined only in the schedule action charts (build 2976,
// enemigos-agachados-apose.md): a copy has no schedule, so it cannot play
// them and stands in its reference pose (the A-pose; crouching bandits at a
// camp). Never seen in a fight.
constexpr uint32_t kScheduleOnlyActions[] = {
#include "common/schedule_actions_2976.inc"
};
bool is_schedule_only(uint32_t action) {
    return std::binary_search(std::begin(kScheduleOnlyActions), std::end(kScheduleOnlyActions), action);
}
constexpr uint32_t kActionStandUp = 0x5BD8B2C2;  // leaving a schedule pose (common chart)

// Read only, for why a sitting or working person only stands at the other player's: a copy goes without the schedule
// identity that gives a person its sit/work clips (read in the exe, never seen live). So the clips an actor holds, next
// to its action: our own people in a schedule action should hold some, the host's copies none (enemy_tick).
constexpr size_t kClipLines = 40;
std::set<uint32_t> g_clips_logged;  // our own people already logged (under g_mutex)
void log_own_clips_locked(uint32_t key, uint32_t action) {
    if (g_clips_logged.size() >= kClipLines || g_clips_logged.count(key)) return;
    const auto clips = game::actor_clip_count(key);
    if (!clips) return;  // not readable: its next action tries again
    g_clips_logged.insert(key);
    log::info("Enemy relay: clips: our own 0x{:08X} holds {} with schedule action 0x{:08X}", key, *clips, action);
}

// Trace bags (common/person_log.h Replaced), under g_mutex. As it happens and as their copy is sent are counted apart,
// or the sends take the lines before anybody puts anything down.
std::map<uint32_t, uint32_t> g_carried;  // a thing (bag, tool: a load of type 7) -> the copied actor it is named with
person_log::Replaced g_replaced_live{400}, g_replaced_at_send{200};

// Caller holds g_mutex. `prev` and `next` as our game had them, before they became wait_default.
void trace_replaced_locked(uint32_t key, uint32_t prev, uint32_t next, bool at_send) {
    uint32_t thing = 0;
    for (const auto& [t, actor] : g_carried) {
        if (actor == key) thing = t;
    }
    if (!(at_send ? g_replaced_at_send : g_replaced_live).take(key, prev, next, thing != 0)) return;
    static const bool told = [] {
        log::info("Trace bags: which schedule action of a person is replaced on their copy (putting a bag down or "
                  "picking it up may be one)? One line per person and change; note the time when you see a bag move.");
        return true;
    }();
    const auto load = g_loads.find(key);
    log::info("Trace bags: person 0x{:08X} \"{}\"{} schedule action 0x{:08X}>0x{:08X} is wait_default on their copy{}",
              key, load == g_loads.end() ? std::string() : enemy_load::name(load->second),
              thing ? std::format(" (carries 0x{:08X})", thing) : std::string(), prev, next,
              at_send ? " (as the copy is sent)" : "");
}

// Caller holds g_mutex. On a copy's main-layer StartActionReq (+4 the action
// before, +8 the new one): a schedule-only action becomes wait_default, and
// so does standing up from one while not fighting (the copy already stands).
// Then the learnt pose (other builds): a schedule-spawned enemy's pose action
// (one that follows no action: +4 = 0) while it is not fighting becomes
// wait_default; only that pose action (and its repeats), of a human (type 3).
void calm_pose_locked(Bytes& req, uint32_t key, bool person, bool at_send) {
    if (req.size() < 12) return;
    if (const auto s = g_sent.find(key); s != g_sent.end() && g_posing.count(s->second)) return;
    {
        const uint32_t prev = u32_at(req.data() + 4), next = u32_at(req.data() + 8);
        const bool from_schedule = prev && is_schedule_only(prev);
        bool changed = false;
        if (from_schedule) {
            std::memcpy(req.data() + 4, &kActionWaitDefault, 4);
            changed = true;
        }
        if (next && (is_schedule_only(next) || (next == kActionStandUp && from_schedule && [&] {
                         auto e = g_engaged.find(key);
                         return e == g_engaged.end() || GetTickCount64() - e->second >= kEngagedMs;
                     }()))) {
            std::memcpy(req.data() + 8, &kActionWaitDefault, 4);
            changed = true;
        }
        if (changed) {
            if (person) trace_replaced_locked(key, prev, next, at_send);
            if (++g_schedule_actions_calmed <= 10 || g_schedule_actions_calmed % 100 == 0) {
                log::info("Enemy relay: 0x{:08X} schedule action 0x{:08X}>0x{:08X} sent as wait_default ({} so far)", key,
                          prev, next, g_schedule_actions_calmed);
            }
            return;
        }
    }
    if (!g_schedule_spawned.count(key)) return;
    auto l = g_loads.find(key);
    if (l == g_loads.end() || l->second.size() < 3 || l->second[2] != 3) return;
    const uint32_t prev = u32_at(req.data() + 4), next = u32_at(req.data() + 8);
    if (!next) return;
    const bool fighting = [&] {
        auto e = g_engaged.find(key);
        return e != g_engaged.end() && GetTickCount64() - e->second < kEngagedMs;
    }();
    auto pose = g_pose_of.find(key);
    if (pose == g_pose_of.end()) {
        if (prev != 0 || fighting) return;
        if (g_pose_of.size() > 2000) g_pose_of.clear();
        pose = g_pose_of.emplace(key, next).first;
    }
    if (next != pose->second || (prev != 0 && prev != pose->second)) return;
    if (person) trace_replaced_locked(key, prev, next, at_send);
    std::memcpy(req.data() + 4, &kActionWaitDefault, 4);
    std::memcpy(req.data() + 8, &kActionWaitDefault, 4);
}

std::string hex_of(const Bytes& v, size_t from, size_t n) {
    std::string s;
    for (size_t i = from; i < v.size() && i < from + n; ++i) s += std::format("{:02X}", v[i]);
    return s;
}

// What our game says about a copied actor that we do not forward (common/person_log.h). All under g_mutex.
person_log::Caps g_unrelayed;
constexpr size_t kMaxCarried = 256;

// Caller holds g_mutex. `thing` is docked on `actor`, or its load names it.
void note_carried_locked(uint32_t thing, uint32_t actor) {
    if (g_carried.size() >= kMaxCarried) g_carried.clear();
    g_carried[thing] = actor;
}

// Caller holds g_mutex. A message of ours that is not forwarded: logged if it names a copied actor or its thing.
void log_unrelayed_locked(bool from_client, uint16_t op, const uint8_t* p, size_t n, uint64_t what = 0) {
    if (g_sent.empty() || g_unrelayed.full()) return;
    uint32_t actor = 0, thing = 0;
    auto hit = person_log::find_key({p, n}, g_sent);
    if (hit) {
        actor = hit->key;
    } else {
        hit = person_log::find_key({p, n}, g_carried);
        if (!hit) return;
        thing = hit->key, actor = g_carried[thing];
        if (!g_sent.count(actor)) return;  // its actor is no longer copied
    }
    const bool person = g_people_sent.count(actor) != 0;
    if (op == kOpDoFrameEventReq) what = person_log::frame_event_of({p, n});
    if (!g_unrelayed.take(op, from_client, person, what)) return;
    // A DoFrameEventReq's frame event (the action, and which event of it) is far behind the key.
    const size_t from = op == kOpDoFrameEventReq && n > kFrameEventHead ? kFrameEventHead - 0x20 : 0;
    log::info("Enemy relay: not forwarded: {} {} {} ({} B) about {} 0x{:08X}{} at +{}, from +{}: {}",
              from_client ? "C>S" : "S>C", sniffer_message_name(op), op, n, person ? "person" : "enemy", actor,
              thing ? std::format(" (its thing 0x{:08X})", thing) : std::string(), hit->at, from,
              hex_of(Bytes(p, p + std::min(n, from + 64)), from, 64));
}

// `epoch`: the partner it was decided for (0 = the current one); another one
// since then and nothing is sent. True if it was sent.
// `townsperson`: people_tick's send; the guest is told, or it takes the copy for an enemy.
bool send_enemy(uint32_t key, const char* why, uint32_t epoch = 0, bool townsperson = false) {
    if (capture_key_alarm()) return false;  // the game uses keys in our range (local_capture.cpp)
    Bytes load, action;
    uint32_t copy = 0;
    std::optional<enemy_twin::Spawn> spawn;  // what the guest may have of its own too (a stage's boss: boss_share.h)
    {
        std::lock_guard lock(g_mutex);
        if (epoch && epoch != g_partner_epoch) return false;
        auto l = g_loads.find(key);
        if (l == g_loads.end() || g_sent.count(key)) return false;
        load = l->second;
        spawn = enemy_twin::spawn_of(load);
        if (!spawn && townsperson) spawn = people::spawn_of(load);  // faction 0
        std::vector<uint32_t> docked;  // the copy goes without these (sanitize_load)
        Bytes scratch = load;
        enemy_load::strip_docked(scratch, &docked);
        for (const uint32_t thing : docked) {
            note_carried_locked(thing, key);
            if (g_unrelayed.take(person_log::kOpDockedAtSend, false, townsperson)) {
                log::info("Enemy relay: not forwarded: thing 0x{:08X} is docked on 0x{:08X}; the copy goes "
                          "without it", thing, key);
            }
        }
        auto a = g_actions.find(key);
        if (a != g_actions.end()) {
            for (const Bytes& b : a->second) action.insert(action.end(), b.begin(), b.end());
        }
        copy = alloc_copy_key_locked();
        if (!copy) {
            log::warn("Enemy relay: enemy 0x{:08X} NOT copied: no free copy key", key);
            return false;
        }
        g_sent[key] = copy;
        if (!epoch) epoch = g_partner_epoch;
    }
    // Keys of OUR world, as the receiver must see them: the enemy gets its
    // copy key, our user and player become the receiver's copies of us.
    translate(load, key, copy);
    translate(action, key, copy);
    const int origin = strip_spawn_identity(load);
    std::string cleaned;
    bool ok = sanitize_load(load, copy, cleaned);
    // A named boss (type 4) is laid out as a person as far as we know: with no origin found it is not, and its
    // copy would bring the stage's spawn id into the guest's game.
    if (ok && load[2] != 3 && origin < 0) ok = false, cleaned = "a named character's load we cannot read";
    if (!ok) {
        std::lock_guard lock(g_mutex);
        g_sent.erase(key);
        g_refused.insert(key);
        log::info("Enemy relay: enemy 0x{:08X} NOT copied: {}", key, cleaned);
        return false;
    }
    // Where it is now goes in its actions: its load and the actions are up to minutes old.
    proto::Vec3 stands;
    proto::Quat turn;
    const bool placed = game::actor_world_transform(key, stands, turn) && !move_parent::near_origin(&stands.x);
    const float here[7] = {stands.x, stands.y, stands.z, turn.x, turn.y, turn.z, turn.w};
    {
        // Its recent actions, each mapped; those still naming our world go, and those on a mount.
        std::lock_guard lock(g_mutex);
        if (origin == 1) g_schedule_spawned.insert(key);
        Bytes kept;
        for (size_t at = 0; at + kStartActionReqSize <= action.size(); at += kStartActionReqSize) {
            Bytes one(action.begin() + at, action.begin() + at + kStartActionReqSize);
            if (on_mount_locked(one.data())) continue;
            calm_pose_locked(one, key, townsperson, true);
            if (!map_message_locked(kOpStartActionReq, one, copy)) continue;
            if (placed) enemy_copy::show(one, kActionMoveData, here, here + 3);
            kept.insert(kept.end(), one.begin(), one.end());
        }
        action.swap(kept);
    }
    Bytes msg(8);
    std::memcpy(msg.data(), &copy, 4);
    const uint32_t n = static_cast<uint32_t>(load.size());
    std::memcpy(msg.data() + 4, &n, 4);
    msg.insert(msg.end(), load.begin(), load.end());
    msg.insert(msg.end(), action.begin(), action.end());
    {
        std::lock_guard lock(g_mutex);
        if (epoch != g_partner_epoch || !g_sent.count(key)) return false;  // the partner went meanwhile
        if (g_corpses.count(key)) {  // it died meanwhile: told before its copy, which would live for ever
            g_sent.erase(key);
            return false;
        }
        if (spawn) {
            g_outgoing.emplace_back(proto::RelKind::EnemyTwin,
                                    enemy_twin::encode({copy, spawn->identity, townsperson}));
        }
        g_outgoing.emplace_back(proto::RelKind::EnemySpawn, std::move(msg));
        // Its current HP right behind (the load carries the HP it was loaded with).
        if (auto hp = g_last_hp.find(key); hp != g_last_hp.end()) {
            Bytes state(2);
            std::memcpy(state.data(), &kOpVaryHPAck, 2);
            Bytes body = hp->second;
            translate(body, key, copy);
            if (map_message_locked(kOpVaryHPAck, body, copy)) {
                state.insert(state.end(), body.begin(), body.end());
                g_outgoing.emplace_back(proto::RelKind::EnemyState, std::move(state));
            }
        }
    }
    std::string name;
    if (load.size() > 0x24) {
        uint32_t chars = 0;
        std::memcpy(&chars, load.data() + 0x20, 4);
        for (uint32_t i = 0; i < chars && i < 40 && 0x24 + 2 * i + 1 < load.size(); ++i) {
            const char c = static_cast<char>(load[0x24 + 2 * i]);
            name.push_back(c >= 0x20 && c < 0x7F ? c : '?');
        }
    }
    static const char* const kOrigin[] = {"no spawn id", "schedule id removed", "camp slot removed",
                                          "sequence id removed"};
    log::info("Enemy relay: sending enemy 0x{:08X} \"{}\" as copy 0x{:08X} ({}; {} B load, {} recent actions, {}; "
              "sanitized: {})",
              key, name, copy, why, n, action.size() / kStartActionReqSize,
              origin < 0 ? "T0 not found" : kOrigin[origin], cleaned);
    return true;
}

void send_picked() {
    if (const auto key = pick_manual()) {
        send_enemy(*key, "picked");
    } else {
        log::info("Enemy relay: no enemy loaded within {:.0f} m", kPickRadius);
    }
}

// Caller holds g_mutex.
void remove_locked(uint32_t key) {
    auto it = g_sent.find(key);
    if (it == g_sent.end()) return;
    Bytes msg(4);
    std::memcpy(msg.data(), &it->second, 4);
    g_retired[it->second - kEnemyCopyBase] = GetTickCount64();
    g_outgoing.emplace_back(proto::RelKind::EnemyRemove, std::move(msg));
    g_sent.erase(it);
    g_people_sent.erase(key);
}

void remove_sent() {
    Bytes msg;
    {
        std::lock_guard lock(g_mutex);
        for (const auto& [key, copy] : g_sent) {
            const size_t at = msg.size();
            msg.resize(at + 4);
            std::memcpy(msg.data() + at, &copy, 4);
            g_retired[copy - kEnemyCopyBase] = GetTickCount64();
        }
        g_sent.clear();
        g_people_sent.clear();
        if (!msg.empty()) g_outgoing.emplace_back(proto::RelKind::EnemyRemove, msg);
    }
    log::info("Enemy relay: removing {} enemy copies", msg.size() / 4);
}

// Ctrl+F7: every enemy fighting us within kPickRadius gets a copy (up to
// kAutoMax); copies of those gone or far away are removed.
constexpr size_t kAutoMax = 8;
constexpr float kAutoDropRadius = 80.0f;
std::atomic<bool> g_auto{false};
std::atomic<bool> g_linked{false};
// A copy goes only after its enemy stayed away that long: during a finisher
// the PLAYER's own position reads wrong for a moment and every copy was
// dropped and sent again (they blinked; live test 2026-10-04).
constexpr uint64_t kFarForMs = 3000, kGoneForMs = 1500;
std::map<uint32_t, uint64_t> g_away_since;  // world NPC key -> first tick it looked far/gone
proto::Vec3 g_me_last{};
uint64_t g_me_last_ms = 0;

// ---- phase 5 on the HOST (fase5-suprimir-enemigos-invitado.md §4.2, §5.7):
// while the guest's enemy zone is on, every zone enemy (the shared predicate,
// common/enemy_load.h) within its radius of us gets a copy, because the guest
// hides its own there: up to kZoneMax, sent those fighting first, then the ones
// nearest the guest; one goes beyond radius + 20 m, unless the guest is near
// it or busy with its camp (zone_pick, common/enemy_zone.h). Outside the zone
// (or in the guest's dry run) the relay works as before.
std::vector<uint32_t> g_learnt_factions;  // under g_mutex: hostile by our own fights (shared with the guest)
constexpr size_t kMaxLearntFactions = 64;
constexpr size_t kCopiesMax = 56;  // with those not of the zone: they get what the zone does not need, 8 at least
constexpr float kZoneDropExtra = 20.0f;
constexpr size_t kZoneSendsPerTick = 6;  // a tick is 500 ms: ~12 loads a second
std::optional<proto::Vec3> g_guest_at;   // under g_mutex: where the guest is (enemy_host_tick)
// More zone enemies than kZoneMax: the nearest kZoneMax to us (the zone's
// centre) get copies, and the radius relayed in our answer shrinks to theirs,
// so the guest hides only those (the golden rule; 7 Oct: 43-54 zone enemies,
// 24 copies, the rest hidden on the guest; enemigos-faltan-invitado-7oct.md §3).
float g_zone_radius = 150.0f;  // under g_mutex: what our answers say
uint64_t g_zone_radius_ms = 0;
float g_answered_radius = 150.0f;
std::atomic<bool> g_relay_running{false};  // enemy_test_loop runs (the host's [dev] enemy_relay=1)
bool g_answered_capable = false;           // what the last answer said (network thread)
size_t g_answered_learnt = 0;
uint64_t g_answered_ms = 0;

// Caller holds g_mutex. The predicate with a camp member judged by its
// leader, both from our world's loads.
bool is_zone_enemy_locked(uint32_t key, const enemy_load::ZoneRules& rules) {
    auto l = g_loads.find(key);
    if (l == g_loads.end()) return false;
    const auto c = enemy_load::zone_check(l->second, rules);
    if (c.verdict == enemy_load::Verdict::Yes) return true;
    if (c.verdict != enemy_load::Verdict::FollowParent) return false;
    auto p = g_loads.find(c.parent);
    if (p == g_loads.end()) return g_led.count(key) != 0;
    return enemy_load::zone_check(p->second, rules).verdict == enemy_load::Verdict::Yes;
}

// Caller holds g_mutex. `key` aimed at or struck one of us: a faction the
// tables do not call hostile is learnt as such for this session, if all the
// rest of the predicate holds (pendiente-3g §3.2 step 4).
void learn_faction_locked(uint32_t key) {
    auto l = g_loads.find(key);
    if (l == g_loads.end() || l->second.size() < 0x20 || l->second[2] != 3) return;
    const uint32_t faction = u32_at(l->second.data() + 0x1C);
    if (!enemy_load::may_learn_faction(faction) || g_learnt_factions.size() >= kMaxLearntFactions ||
        std::find(g_learnt_factions.begin(), g_learnt_factions.end(), faction) != g_learnt_factions.end()) {
        return;
    }
    const uint32_t one[] = {faction};
    if (enemy_load::zone_check(l->second, {g_partner_zone.caution, one}).verdict == enemy_load::Verdict::No) return;
    g_learnt_factions.push_back(faction);
    log::info("Enemy relay: faction {} learnt as hostile (0x{:08X} \"{}\" fought one of us)", faction, key,
              enemy_load::name(l->second));
}

// Caller holds g_mutex. Fighting one of us (enemy_load::fights_us): a blow or battle state in the last kEngagedMs,
// or a hostile one that turned on one of us in the last kAimedMs.
bool fighting_locked(uint32_t key, uint64_t now) {
    const auto e = g_engaged.find(key);
    const auto a = g_at_us.find(key);
    const auto l = g_loads.find(key);
    const auto head = l != g_loads.end() ? enemy_load::read_head(l->second) : std::nullopt;
    return enemy_load::fights_us(head ? head->faction : 0, e != g_engaged.end() && now - e->second < kEngagedMs,
                                 a != g_at_us.end() && now - a->second < kAimedMs);
}

// Every 30 s while the zone is on: why the persons loaded near us are not zone
// enemies (counted by reason, and by faction), and once for each reason (one is
// "shared") the load of the nearest, so a log shows what a new build moved in it.
uint64_t g_zone_reject_ms = 0;
std::string g_zone_reject_last;
std::set<std::string> g_zone_dumped;
void zone_reject_log(float radius, const proto::Vec3& me, const enemy_load::ZoneRules& rules, uint64_t now) {
    if (now - g_zone_reject_ms < 30000) return;
    g_zone_reject_ms = now;
    std::vector<uint32_t> keys;
    {
        std::lock_guard lock(g_mutex);
        for (const auto& [key, load] : g_loads) {
            if (load.size() >= 3 && load[2] == 3) keys.push_back(key);
        }
    }
    std::map<std::string, int> why;
    int nearby = 0, yes = 0;
    std::map<std::string, std::pair<float, Bytes>> nearest;
    for (uint32_t key : keys) {
        const auto p = game::actor_world_position(key);
        if (!p) continue;
        const float d = enemy_load::flat_distance(*p, me);
        if (d > radius) continue;
        ++nearby;
        std::lock_guard lock(g_mutex);
        auto l = g_loads.find(key);
        if (l == g_loads.end()) continue;
        const auto c = enemy_load::zone_check(l->second, rules);
        const bool shared = c.verdict != enemy_load::Verdict::No;
        const uint32_t faction = l->second.size() >= 0x20 ? u32_at(l->second.data() + 0x1C) : 0;
        if (shared) ++yes;
        else ++why[std::format("{} (faction {})", c.why, faction)];
        // A hostile-looking one (a faction, not an animal or a civilian) is
        // the one worth seeing.
        if (!faction) continue;
        auto& closest = nearest[shared ? "shared" : c.why];
        if (closest.second.empty() || d < closest.first) closest = {d, l->second};
    }
    std::string text;
    for (const auto& [w, n] : why) text += std::format("{}{} x{}", text.empty() ? "" : ", ", w, n);
    const std::string line = std::format("{} persons within {:.0f} m, {} zone enemies{}{}", nearby, radius, yes,
                                         text.empty() ? "" : "; turned down: ", text);
    if (line != g_zone_reject_last) {
        g_zone_reject_last = line;
        log::info("Enemy relay: zone check: {}", line);
    }
    for (const auto& [reason, one] : nearest) {
        if (!g_zone_dumped.insert(reason).second) continue;
        const auto& [d, load] = one;
        const auto h = enemy_load::read_head(load);
        const auto o = enemy_load::origin(load);
        const auto at = enemy_load::origin_at(load);
        log::info("Enemy relay: nearest enemy \"{}\" ({:.0f} m, {} B, faction {}, variant {}, origin {} 0x{:08X}/{}, "
                  "T0 at {}, node at {}, stage at {}): {}. Please report these lines.",
                  enemy_load::name(load), d, load.size(), h ? h->faction : 0, h ? h->variant : 0,
                  static_cast<char>(o.kind), o.id, o.sub, at ? static_cast<int64_t>(at->t0) : -1, at ? at->node : 0,
                  at ? at->stage : 0, reason);
        log::info("Enemy relay: load head {}", hex_of(load, 0, 0x60));
        // From the signature to past the stage; with no T0, the part of the load that has it.
        const size_t from = at ? at->t0 - 26 : load.size() / 2;
        for (size_t i = from; i < load.size() && i < from + (at ? 1500 : 4000); i += 500) {
            log::info("Enemy relay: load +{} {}", i, hex_of(load, i, 500));
        }
        log::info("Enemy relay: load end {}", hex_of(load, load.size() > 200 ? load.size() - 200 : 0, 200));
    }
}

// Caller holds g_mutex. A living enemy of a stage of ours (a quest's, a boss): its copy stays through scenes and
// pauses without a blow, while it is near.
bool is_stage_fight_locked(uint32_t key) {
    if (g_corpses.count(key)) return false;
    const auto l = g_loads.find(key);
    const auto head = l != g_loads.end() ? enemy_load::read_head(l->second) : std::nullopt;
    return head && (enemy_load::is_excluded_variant(head->variant) || enemy_load::from_quest_stage(l->second));
}

// The living zone enemies that zone_pick() wants at the guest, copied already or not, and the radius to relay for
// them (50 m at least: with more than kZoneMax within 50 m some hidden ones get no copy, logged).
struct ZonePick {
    std::vector<ZoneEnemy> all;
    float radius = 0;
};
ZonePick pick_zone(const PartnerZone& z, const proto::Vec3& me) {
    std::vector<ZoneEnemy> loaded;
    std::vector<uint32_t> refused;  // of the zone, but could not be copied (send_enemy)
    std::optional<proto::Vec3> guest;
    const uint64_t now = GetTickCount64();
    {
        std::lock_guard lock(g_mutex);
        guest = g_guest_at;
        const enemy_load::ZoneRules rules{z.caution, g_learnt_factions};
        for (const auto& [key, load] : g_loads) {
            if (load.size() < 3 || load[2] != 3 || g_corpses.count(key)) continue;
            if (!is_zone_enemy_locked(key, rules)) continue;
            if (g_refused.count(key)) {
                refused.push_back(key);
                continue;
            }
            const auto tail = parse_tail(load);
            loaded.push_back({key, tail && tail->parent ? tail->parent : key, g_sent.count(key) != 0,
                              fighting_locked(key, now)});
        }
    }
    ZonePick out;
    for (ZoneEnemy& e : loaded) {
        const auto p = game::actor_world_position(e.key);
        if (!p) continue;
        e.d_host = enemy_load::flat_distance(*p, me);
        e.d_guest = guest ? enemy_load::flat_distance(*p, *guest) : e.d_host;
        out.all.push_back(e);
    }
    float r = zone_pick(out.all, z.radius);
    // The guest judges by the load alone and would hide its own of these too: it hides only nearer than the nearest.
    for (uint32_t key : refused) {
        if (const auto p = game::actor_world_position(key)) r = std::min(r, enemy_load::flat_distance(*p, me) - 2.0f);
    }
    if (r < proto::kMinZoneRadius) {
        static std::atomic<uint64_t> told{0};
        if (told++ % 120 == 0) {
            log::warn("Enemy relay: more than {} zone enemies within {:.0f} m, or one that cannot be copied: some the "
                      "guest hides get no copy", kZoneMax, proto::kMinZoneRadius);
        }
    }
    out.radius = std::max(proto::kMinZoneRadius, r);
    return out;
}

// Far from both of us: measured from the host alone, one that fought the guest vanished when the host walked off.
bool far_from_us(const proto::Vec3& at, const proto::Vec3& me) {
    std::lock_guard lock(g_mutex);
    return distance(at, me) > kAutoDropRadius && !(g_guest_at && distance(at, *g_guest_at) <= kAutoDropRadius);
}

// The townsfolk near either of us (common/people.h), after the enemies and with what they left of the tick's sends; and
// at most once a second the list of the civilians near us that have no copy.
uint64_t g_people_ms = 0, g_unsettled_ms = 0;  // unsettled: we travelled or loaded, not everybody may be here yet
void people_tick(const proto::Vec3& me, uint64_t now, uint32_t epoch, size_t sends) {
    constexpr uint64_t kSettleMs = 10000;
    struct One {
        uint32_t key;
        bool sent, wanted;  // wanted: it may get a copy of its own accord
        bool as_enemy;      // its copy is an enemy's (it fights): the guest still keeps its own townsperson
        enemy_twin::Spawn spawn;
        float d_host, d;  // metres from us, and from the nearer of us
    };
    std::vector<uint32_t> civilians, gone;
    static people::CivilianLog told;  // this thread's
    std::vector<std::string> lines;
    std::optional<proto::Vec3> guest;
    {
        std::lock_guard lock(g_mutex);
        guest = g_guest_at;
        for (const auto& [key, load] : g_loads) {  // the head alone: the game's thread waits for this lock
            const auto head = enemy_load::read_head(load);
            if (head && head->type == 3 && people::is_civilian(head->faction)) civilians.push_back(key);
        }
        for (uint32_t key : g_people_sent) {
            if (!g_loads.count(key)) gone.push_back(key);
        }
    }
    std::vector<One> close_by;
    for (uint32_t key : civilians) {
        const auto at = game::actor_world_position(key);
        if (!at) continue;
        const float d_host = enemy_load::flat_distance(*at, me);
        const float d = guest ? std::min(d_host, enemy_load::flat_distance(*at, *guest)) : d_host;
        std::lock_guard lock(g_mutex);
        const auto l = g_loads.find(key);
        if (l == g_loads.end()) continue;
        if (d > people::kDropM) {
            if (g_people_sent.count(key)) gone.push_back(key);
            continue;
        }
        if (auto line = told.line(key, l->second)) lines.push_back(std::move(*line));
        if (const auto spawn = people::spawn_of(l->second)) {
            const bool wanted = !g_corpses.count(key) && !g_refused.count(key) && people::alone(l->second);
            const bool sent = g_sent.count(key) != 0;
            close_by.push_back({key, sent, wanted, sent && !g_people_sent.count(key), *spawn, d_host, d});
        }
    }
    for (const auto& line : lines) log::info("{}", line);
    std::sort(close_by.begin(), close_by.end(), [](const One& a, const One& b) { return a.d < b.d; });
    size_t copies = 0;
    {
        std::lock_guard lock(g_mutex);
        if (epoch != g_partner_epoch) return;
        for (uint32_t key : gone) {
            log::info("People: 0x{:08X} is gone or far from both of us; its copy removed", key);
            remove_locked(key);
        }
        copies = g_people_sent.size();
    }
    bool waiting = false;
    people::List list;
    for (One& p : close_by) {
        if (p.wanted && !p.sent && p.d <= people::kNearM && copies < people::kMax) {
            if (sends < kZoneSendsPerTick && send_enemy(p.key, "a townsperson", epoch, true)) {
                std::lock_guard lock(g_mutex);
                g_people_sent.insert(p.key);
                ++sends, ++copies, p.sent = true;
            } else {
                waiting = true;
            }
        }
        if ((!p.sent || p.as_enemy) && p.d_host <= people::kDropM) list.apart.push_back(p.spawn);
    }
    if (now - g_people_ms < 1000) return;
    g_people_ms = now;
    list.complete = !waiting && now - g_unsettled_ms >= kSettleMs;
    Bytes bytes = people::encode(list);
    std::lock_guard lock(g_mutex);
    if (epoch != g_partner_epoch || bytes == g_people_told) return;
    g_people_told = bytes;
    g_outgoing.emplace_back(proto::RelKind::People, std::move(bytes));
    log::info("People: {} copied for the other player, {} near us with no copy{}", copies, list.apart.size(),
              list.complete ? " | complete" : "");
}

void zone_tick(const PartnerZone& z, const proto::Vec3& me, bool me_jumped, uint64_t now, uint32_t epoch) {
    std::map<uint32_t, uint32_t> sent;
    std::vector<uint32_t> learnt;
    float radius = z.radius;
    {
        std::lock_guard lock(g_mutex);
        if (epoch != g_partner_epoch) return;
        sent = g_sent;
        learnt = g_learnt_factions;
    }
    if (me_jumped || sniffer_world_loading()) g_unsettled_ms = now;
    const ZonePick pick = me_jumped ? ZonePick{} : pick_zone(z, me);
    const auto& all = pick.all;
    std::set<uint32_t> with_guest;
    for (const auto& e : all) {
        if (e.with_guest) with_guest.insert(e.key);
    }
    if (!me_jumped) {
        const float want = pick.radius;
        std::lock_guard lock(g_mutex);
        // Down at once (the guest hides less), up at most every 3 s; 5 m steps.
        if (std::fabs(want - g_zone_radius) >= 5.0f && (want < g_zone_radius || now - g_zone_radius_ms >= 3000)) {
            log::info("Enemy relay: {} zone enemies within {:.0f} m or with the guest: relaying {} (zone radius "
                      "{:.0f} m)",
                      all.size(), z.radius, std::min(all.size(), kZoneMax), want);
            g_zone_radius = want;
            g_zone_radius_ms = now;
        }
        radius = g_zone_radius;
    }
    const enemy_load::ZoneRules rules{z.caution, learnt};
    std::vector<std::pair<float, uint32_t>> spare;  // copies that make room for others when full: metres, key
    std::set<uint32_t> townsfolk;
    {
        std::lock_guard lock(g_mutex);
        townsfolk = g_people_sent;
    }
    for (const auto& [key, copy] : sent) {
        if (townsfolk.count(key)) continue;  // people_tick's
        bool zone_enemy, fighting;
        {
            std::lock_guard lock(g_mutex);
            zone_enemy = is_zone_enemy_locked(key, rules);
            // A townsman's day is a schedule in no table, so it reads as a stage's: calm, he stayed an enemy's copy
            // for good. It goes, and people_tick sends him again as a townsperson (a scene's stays).
            const auto l = g_loads.find(key);
            const auto man = z.people && l != g_loads.end() ? people::spawn_of(l->second) : std::nullopt;
            fighting = !zone_enemy &&
                       (fighting_locked(key, now) || ((!man || man->stage) && is_stage_fight_locked(key)));
        }
        const auto p = game::actor_world_position(key);
        const float d = p ? enemy_load::flat_distance(*p, me) : 0.0f;
        const bool gone = !p, outside = !me_jumped && !with_guest.count(key) && d > radius;
        // Not while it is near the guest either: one that just fell there, or that found no room.
        const bool too_far = outside && d > radius + kZoneDropExtra && far_from_us(*p, me);
        if (outside && zone_enemy) spare.emplace_back(d, key);
        // Not a zone enemy but fighting one of us (sent by the fallback
        // below): kept like an automatic copy, while it is near one of us.
        if (fighting && !gone && (me_jumped || !far_from_us(*p, me))) {
            g_away_since.erase(key);
            continue;
        }
        if (zone_enemy && !gone && !too_far) {
            g_away_since.erase(key);
            continue;
        }
        if (zone_enemy || fighting) {
            auto [it, first] = g_away_since.try_emplace(key, now);
            if (now - it->second < (gone ? kGoneForMs : kFarForMs)) continue;
            g_away_since.erase(it);
        }
        // Not a zone enemy, and its fight is over (or a copy from before the
        // zone): the guest gets its own back, so this one goes at once.
        std::lock_guard lock(g_mutex);
        remove_locked(key);
        log::info("Enemy relay: enemy 0x{:08X} {}; its copy 0x{:08X} removed", key,
                  gone ? "is gone" : fighting ? "is far" : !zone_enemy ? "is not a zone enemy" : "left the zone", copy);
    }
    if (me_jumped) return;
    std::vector<const ZoneEnemy*> wanted;  // not copied yet
    // The zone's and the others count apart: a full zone kept a boss or a quest's enemy from the guest, and those
    // took the place of zone enemies that the guest hides.
    size_t count = 0, others = 0;
    {
        std::lock_guard lock(g_mutex);
        for (const auto& c : all) {
            if ((c.with_guest || c.d_host <= radius) && !g_sent.count(c.key)) wanted.push_back(&c);
        }
        for (const auto& [key, copy] : g_sent) {
            if (!g_people_sent.count(key)) ++(is_zone_enemy_locked(key, rules) ? count : others);
        }
        // Full: corpses make room (the guest keeps one with its loot), then
        // copies beyond the radius (kept by kZoneDropExtra), farthest first.
        if (count >= kZoneMax && !wanted.empty()) {
            std::erase_if(spare, [](const auto& s) { return !g_sent.count(s.second) || g_corpses.count(s.second); });
            for (const auto& [key, copy] : g_sent) {
                if (g_corpses.count(key) && is_zone_enemy_locked(key, rules)) spare.emplace_back(1e9f, key);
            }
            std::sort(spare.rbegin(), spare.rend());
            for (const auto& [d, key] : spare) {
                if (count + wanted.size() <= kZoneMax) break;
                log::info("Enemy relay: enemy 0x{:08X} ({}) makes room for a nearer one; its copy removed", key,
                          g_corpses.count(key) ? std::string("dead") : std::format("{:.0f} m", d));
                remove_locked(key);
                --count;
            }
        }
    }
    // They load there two a second (g_load_rate): who fights first, then who is nearest to the guest.
    std::sort(wanted.begin(), wanted.end(), [](const ZoneEnemy* a, const ZoneEnemy* b) {
        return std::pair(!a->engaged, a->d_guest) < std::pair(!b->engaged, b->d_guest);
    });
    size_t sends = 0;
    // An enemy fighting one of us goes even when the zone predicate turns it
    // down: a quest's enemy or a boss, and on 1.0.0.3840 it turned every enemy
    // down and the guest saw none (tester's log, 27 Nov). The guest hides its
    // own one of the same then (EnemyTwin).
    auto fighters = candidates();
    std::sort(fighters.begin(), fighters.end(), [](const Candidate& a, const Candidate& b) { return a.d < b.d; });
    for (const auto& c : fighters) {
        if (others >= kCopiesMax - std::min(all.size(), kZoneMax) || sends >= kZoneSendsPerTick) break;
        if (!c.engaged) continue;
        {
            std::lock_guard lock(g_mutex);
            if (is_zone_enemy_locked(c.key, rules)) continue;  // the zone's own (within its radius or not)
        }
        if (send_enemy(c.key, "fighting you, not a zone enemy", epoch)) ++others, ++sends;
    }
    for (const ZoneEnemy* c : wanted) {
        if (count >= kZoneMax || sends >= kZoneSendsPerTick) break;
        if (send_enemy(c->key, c->engaged ? "zone, fighting" : "zone", epoch)) ++count, ++sends;
    }
    if (z.people) people_tick(me, now, epoch, sends);
    zone_reject_log(z.radius, me, rules, now);
}

// The guest's dry run: what we would copy, logged when it changes.
std::set<uint32_t> g_dry_zone_logged;  // under g_mutex
uint64_t g_dry_zone_ms = 0;
void zone_dry_log(const PartnerZone& z, const proto::Vec3& me, uint64_t now) {
    if (now - g_dry_zone_ms < 2000) return;
    g_dry_zone_ms = now;
    const auto list = pick_zone(z, me).all;
    std::set<uint32_t> keys;
    for (size_t i = 0; i < list.size() && i < kZoneMax; ++i) keys.insert(list[i].key);
    std::string text;
    {
        std::lock_guard lock(g_mutex);
        if (keys == g_dry_zone_logged) return;
        g_dry_zone_logged = keys;
        for (size_t i = 0; i < list.size() && i < kZoneMax; ++i) {
            auto l = g_loads.find(list[i].key);
            text += std::format("{}0x{:08X} \"{}\" {:.0f} m", i ? ", " : "", list[i].key,
                                l != g_loads.end() ? enemy_load::name(l->second) : std::string(), list[i].d_host);
        }
    }
    log::info("Enemy relay: zone (the guest's dry run) WOULD copy {} of {} zone enemies within {:.0f} m{}{}",
              keys.size(), list.size(), z.radius, keys.empty() ? "" : ": ", text);
}

// Bosses are the guest's to see only while both share them.
void drop_unshared_bosses() {
    if (story_shared()) return;
    std::lock_guard lock(g_mutex);
    std::vector<uint32_t> bosses;
    for (const auto& [key, copy] : g_sent) {
        const auto l = g_loads.find(key);
        const auto head = l != g_loads.end() ? enemy_load::read_head(l->second) : std::nullopt;
        if (head && enemy_load::is_excluded_variant(head->variant)) bosses.push_back(key);
    }
    for (uint32_t key : bosses) {
        remove_locked(key);
        log::info("Enemy relay: boss 0x{:08X}: boss fights are not shared any more; its copy removed", key);
    }
}

void auto_tick() {
    drop_unshared_bosses();
    const auto me = my_position();
    if (!me) return;
    const uint64_t now = GetTickCount64();
    // Our own position jumped: not to be trusted this tick.
    const bool me_jumped = g_me_last_ms && now - g_me_last_ms < 2000 && distance(*me, g_me_last) > 30.0f;
    if (!me_jumped) {
        g_me_last = *me;
        g_me_last_ms = now;
    }
    PartnerZone zone;
    uint32_t epoch = 0;
    {
        std::lock_guard lock(g_mutex);
        zone = g_partner_zone;
        epoch = g_partner_epoch;
    }
    if (zone.on && !zone.dry) {
        zone_tick(zone, *me, me_jumped, now, epoch);
        return;
    }
    if (zone.on) zone_dry_log(zone, *me, now);
    std::map<uint32_t, uint32_t> sent;
    {
        std::lock_guard lock(g_mutex);
        sent = g_sent;
    }
    for (const auto& [key, copy] : sent) {
        const auto p = game::actor_world_position(key);
        const bool gone = !p, too_far = p && !me_jumped && far_from_us(*p, *me);
        if (!gone && !too_far) {
            g_away_since.erase(key);
            continue;
        }
        auto [it, first] = g_away_since.try_emplace(key, now);
        if (now - it->second < (gone ? kGoneForMs : kFarForMs)) continue;
        g_away_since.erase(it);
        std::lock_guard lock(g_mutex);
        remove_locked(key);
        log::info("Enemy relay: enemy 0x{:08X} {}; its copy 0x{:08X} removed", key, gone ? "is gone" : "is far",
                  copy);
    }
    size_t count = 0;
    {
        std::lock_guard lock(g_mutex);
        count = g_sent.size();
    }
    auto list = candidates();
    std::sort(list.begin(), list.end(), [](const Candidate& a, const Candidate& b) { return a.d < b.d; });
    for (const auto& c : list) {
        if (count >= kAutoMax || me_jumped) break;
        if (!c.engaged) continue;
        send_enemy(c.key, "fighting you");
        ++count;
    }
}

uint64_t steady_now_ms() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

struct Died {
    uint64_t came, due;  // when its death came; when the guest's game gets it (steady ms)
    int actions = 3;     // still to log
};
std::map<uint32_t, Died> g_dying;       // host: copied enemies that just died (under g_mutex)
std::map<uint32_t, Died> g_copy_death;  // guest: copies that just died (network thread)

// The first actions after a death, on both sides, so a test can compare the two screens: on the host, the falls its
// game picked for its enemy and which way it faced; on the guest, what arrived of them for the copy (that is not yet
// proof they played).
void log_after_death(std::map<uint32_t, Died>& died, uint32_t key, const char* who, const Bytes& req) {
    const auto d = died.find(key);
    if (d == died.end()) return;
    const uint64_t since = steady_now_ms() - d->second.came;
    static std::atomic<int> logged{0};
    if (since < 5000 && logged++ < 60) {
        float at[3], rot[4];
        log::info("Enemy relay: {} 0x{:08X} {} ms after its death: action 0x{:08X} lower 0x{:08X}, {}", who, key, since,
                  u32_at(req.data() + 8), u32_at(req.data() + off::kActionLowerNew),
                  enemy_copy::shown(req, kActionMoveData, at, rot)
                      ? std::format("yaw {:.2f} at ({:.1f}, {:.1f})",
                                    hit_batch::yaw_of({rot[0], rot[1], rot[2], rot[3]}), at[0], at[2])
                      : std::string("no place in it"));
    }
    if (!--d->second.actions || since >= 5000) died.erase(d);
}

// Caller holds g_mutex. A buff on a copied enemy of ours: true if it is a knock, the only kind relayed. The lines say
// which buffs follow a hit: every knock (up to 200), and each other one once.
bool note_enemy_buff_locked(const uint8_t* p, size_t n, uint32_t key, uint32_t copy) {
    static std::set<uint32_t> s_others;
    static uint32_t s_knocks = 0;
    const bool knock = hit_batch::is_knock_buff(p, n);
    const uint32_t id = u32_at(p + hit_batch::kBuffId), source = u32_at(p + hit_batch::kBuffSource);
    if (knock ? s_knocks++ < 200 : s_others.size() < 40 && s_others.insert(id).second) {
        log::info("Enemy relay: buff {} on our 0x{:08X} (copy 0x{:08X}) from {}: {}{}", id, key, copy,
                  source == capture_own_player_key() ? std::string("us")
                  : source == kPuppetPlayer          ? std::string("the other player")
                                                     : std::format("0x{:08X}", source),
                  knock ? "a knock, sent" : "not a knock, not sent",
                  knock && s_knocks <= 5 ? ", " + hex_of(Bytes(p, p + n), 0, n) : std::string());
    }
    return knock;
}

}  // namespace

uint32_t enemy_variant(uint32_t key) {
    std::lock_guard lock(g_mutex);
    auto l = g_loads.find(key);
    return l != g_loads.end() && l->second.size() >= 0x1C ? u32_at(l->second.data() + 0x18) : 0;
}

uint32_t enemy_copy_of(uint32_t key) {
    std::lock_guard lock(g_mutex);
    auto c = g_sent.find(key);
    return c != g_sent.end() ? c->second : 0;
}

void enemy_note_equip(uint32_t key, const std::vector<std::pair<uint32_t, uint16_t>>& items) {
    std::lock_guard lock(g_mutex);
    if (g_sent.empty()) return;
    std::string list;
    for (const auto& [item, slot] : items) list += std::format(" 0x{:X}@{}", item, slot);
    if (!g_sent.count(key)) {  // a few, to see that the writer runs for others and under which keys
        static int others = 0;
        if (others++ < 10) {
            log::info("Enemy relay: our game equipped actor 0x{:08X}, which has no copy:{}", key, list);
        }
        return;
    }
    const bool person = g_people_sent.count(key) != 0;
    const std::string said = std::format("{:08X}{}", key, list);
    const uint64_t what = person_log::what_of({reinterpret_cast<const uint8_t*>(said.data()), said.size()});
    if (!g_unrelayed.take(person_log::kOpOtherEquipItemAck, false, person, what)) return;
    log::info("Enemy relay: not forwarded: our game equipped {} 0x{:08X} (item@slot):{}",
              person ? "person" : "enemy", key, list);
}

uint32_t enemy_original_of(uint32_t copy) {
    std::lock_guard lock(g_mutex);
    for (const auto& [key, c] : g_sent) {
        if (c == copy) return key;
    }
    return 0;
}

bool enemy_hostile_in_combat(uint32_t key) {
    if (suppress_is_hidden(key)) return false;  // held out of our client (native_suppress.h)
    const uint64_t now = GetTickCount64();
    std::lock_guard lock(g_mutex);
    // Load +0x1C: faction key, 0 for animals and civilians (enemigos-del-anfitrion.md §1.1). Type 4: a boss.
    auto l = g_loads.find(key);
    if (l == g_loads.end() || l->second.size() < 0x20 || (l->second[2] != 3 && l->second[2] != 4) ||
        u32_at(l->second.data() + 0x1C) == 0) {
        return false;
    }
    auto a = g_at_us.find(key);
    // Aiming at one of us is the AI's own decision to fight us: an archer
    // shooting from afar sends no battle state and lands no blow for long.
    return a != g_at_us.end() && now - a->second < kAimedMs;
}

bool enemy_is_civilian(uint32_t key) {
    std::lock_guard lock(g_mutex);
    return g_people_sent.count(key) != 0;  // one that was sent because it fights is an enemy, whatever its faction
}

bool enemy_guest_may_hit(uint32_t key) {
    bool townsperson = false, fighting = false;
    {
        std::lock_guard lock(g_mutex);
        townsperson = g_people_sent.count(key) != 0;
        fighting = fighting_locked(key, GetTickCount64());
    }
    // One who only looked at a player is no fight: a townsman takes the guest's blows only in one.
    if (townsperson) return fighting && enemy_hostile_in_combat(key);
    if (enemy_hostile_in_combat(key)) return true;
    if (suppress_is_hidden(key)) return false;
    std::lock_guard lock(g_mutex);
    if (!g_partner_zone.on || g_partner_zone.dry || !g_sent.count(key)) return false;
    auto l = g_loads.find(key);
    if (l == g_loads.end() || l->second.size() < 0x20 || l->second[2] != 3 || u32_at(l->second.data() + 0x1C) == 0) {
        return false;
    }
    return is_zone_enemy_locked(key, {g_partner_zone.caution, g_learnt_factions});
}

bool enemy_held_by_us(uint32_t key) {
    const uint32_t own = capture_own_player_key();
    return own && last_action_parent(key) == own;
}

void enemy_note_guest_blow(uint32_t key) {
    std::lock_guard lock(g_mutex);
    if (g_loads.count(key)) g_engaged[key] = g_at_us[key] = GetTickCount64();
}

void enemy_observe_s2c(const uint8_t* packet, size_t size) {
    if (size < 5) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    const uint8_t* p = packet + 5;
    const size_t n = size - 5;
    if ((op == kOpVaryHPAck || op == kOpNotifyHandleDeadAck || op == kOpAttackTargetAck ||
         op == kOpApplyActionRestrictionAck || (op == fx::kOpApplyBuff && n == hit_batch::kBuffSize)) &&
        n >= 4) {
        const uint32_t key = u32_at(p);
        std::lock_guard lock(g_mutex);
        if (op == kOpAttackTargetAck && n >= 8) {
            const uint32_t attacker = u32_at(p + 4), own = capture_own_player_key();
            const uint64_t t = GetTickCount64();
            if (own && attacker == own && g_loads.count(key)) g_engaged[key] = t;
            if (own && key == own && g_loads.count(attacker)) {
                g_engaged[attacker] = t, g_at_us[attacker] = t;
                learn_faction_locked(attacker);
            }
        }
        if (op == kOpVaryHPAck && g_loads.count(key)) g_last_hp[key] = Bytes(p, p + n);
        if (op == kOpNotifyHandleDeadAck && g_loads.count(key)) g_corpses.insert(key);
        auto sent = g_sent.find(key);
        if (sent == g_sent.end()) return;
        if (op == fx::kOpApplyBuff && !note_enemy_buff_locked(p, n, key, sent->second)) return;
        Bytes msg(2);
        std::memcpy(msg.data(), &op, 2);
        Bytes body(p, p + n);
        translate(body, key, sent->second);
        if (!map_message_locked(op, body, sent->second)) return;
        msg.insert(msg.end(), body.begin(), body.end());
        if (op == kOpVaryHPAck || op == kOpNotifyHandleDeadAck) {
            g_outgoing.emplace_back(proto::RelKind::EnemyState, std::move(msg));
            if (op == kOpNotifyHandleDeadAck) {
                if (g_dying.size() > 64) g_dying.clear();
                g_dying.insert_or_assign(key, Died{steady_now_ms(), 0});
            }
        } else if (g_out_events.size() < 512) {
            g_out_events.push_back({proto::EventKind::EnemyAct, std::move(msg)});
        }
        return;
    }
    if (op != kOpActorLoadDataAck && op != kOpRemoveActorAck) {
        std::lock_guard lock(g_mutex);
        log_unrelayed_locked(false, op, p, n);
    }
    if (op == kOpActorLoadDataAck && n >= 7) {
        std::lock_guard lock(g_mutex);
        if (g_known.size() > 20000) g_known.clear();
        for (size_t at = 0; at + 7 <= n;) {
            uint16_t rl;
            std::memcpy(&rl, p + at, 2);
            if (rl < 5 || at + 2 + rl > n) break;
            const uint32_t k = u32_at(p + at + 3);
            if (!is_network_key(k)) g_known[k] = p[at + 2];
            // A thing that names a copied actor: a bag or tool it just put down or took up.
            if (p[at + 2] == 7 && !is_network_key(k)) {
                if (const auto hit = person_log::find_key({p + at + 2, rl}, g_sent, rl)) {
                    note_carried_locked(k, hit->key);
                    log_unrelayed_locked(false, op, p + at + 2, rl, k);
                }
            }
            at += 2 + static_cast<size_t>(rl);
        }
    }
    if (op == kOpActorLoadDataAck && n >= 0x40) {
        // One record: u16 len | u8 type | u32 key | u32 owner | ...
        uint16_t len;
        std::memcpy(&len, p, 2);
        const uint8_t type = p[2];
        const uint32_t key = u32_at(p + 3), owner = u32_at(p + 7);
        // Type 4 (named characters): only a boss can be an enemy to copy.
        if (static_cast<size_t>(len) + 2 != n || !keys::is_game_world_key(key) || owner != 0 ||
            (type != 3 && type != 6 && !(type == 4 && enemy_load::is_excluded_variant(u32_at(p + 0x18))))) {
            return;
        }
        std::lock_guard lock(g_mutex);
        if (g_loads.size() > 1500) {
            g_loads.clear(), g_actions.clear(), g_engaged.clear(), g_at_us.clear(), g_schedule_spawned.clear();
            g_corpses.clear(), g_led.clear();
        }
        g_loads[key] = Bytes(p, p + n);
    } else if (op == kOpRemoveActorAck && n >= 10) {
        // 04 | u32 | u8 reason | keys...
        std::lock_guard lock(g_mutex);
        for (size_t i = 6; i + 4 <= n; i += 4) {
            const uint32_t key = u32_at(p + i);
            if (const auto thing = g_carried.find(key); thing != g_carried.end()) {
                const uint32_t actor = thing->second;
                if (g_sent.count(actor) && g_unrelayed.take(op, false, g_people_sent.count(actor) != 0, key)) {
                    log::info("Enemy relay: not forwarded: thing 0x{:08X} of 0x{:08X} removed (reason {})", key, actor,
                              p[5]);
                }
                g_carried.erase(thing);
            }
            if (const auto l = g_loads.find(key); l != g_loads.end()) {
                const auto tail = parse_tail(l->second);
                if (tail && !tail->children.empty() && is_zone_enemy_locked(key, {true, g_learnt_factions})) {
                    for (uint32_t c : tail->children) {
                        if (g_loads.count(c)) g_led.insert(c);
                    }
                }
            }
            g_led.erase(key);
            g_loads.erase(key);
            g_actions.erase(key);
            g_engaged.erase(key);
            g_at_us.erase(key);
            g_schedule_spawned.erase(key);
            g_pose_of.erase(key);
            g_last_hp.erase(key);
            g_known.erase(key);
            g_refused.erase(key);
            g_corpses.erase(key);
            if (const auto sent = g_sent.find(key); sent != g_sent.end()) {
                if (static int lines = 0; lines++ < 300) {
                    log::info("Enemy relay: enemy 0x{:08X} left our world (reason {}); its copy 0x{:08X} removed", key,
                              p[5], sent->second);
                }
            }
            remove_locked(key);
        }
    }
}

namespace {
// For the log: whether our own game holds and turns a villager of ours that we talk to, which the other player sees on
// the copy. Read only.
void log_own_talk(uint32_t key, bool starts) {
    {
        std::lock_guard lock(g_mutex);
        if (!g_people_sent.count(key)) return;
    }
    proto::Vec3 at;
    proto::Quat turn;
    const auto me = my_position();
    if (!me || !game::actor_world_transform(key, at, turn)) return;
    const float off = std::remainder(hit_batch::yaw_of(turn) - hit_batch::yaw_of(people::facing(at, *me)),
                                     2 * std::numbers::pi_v<float>);
    log::info("Talk: your conversation with shared villager 0x{:08X} {}: it is at ({:.1f}, {:.1f}), {:.0f} degrees off "
              "facing you",
              key, starts ? "starts" : "ends", at.x, at.z, std::fabs(off) * 180 / std::numbers::pi_v<float>);
}
}  // namespace

void enemy_observe_c2s(const uint8_t* packet, size_t size) {
    if (size < 5 + 4) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    if (op != kOpStartActionReq && op != kOpRotateActorReq) {
        std::lock_guard lock(g_mutex);
        log_unrelayed_locked(true, op, packet + 5, size - 5);
    }
    if (op == people::kOpSetQuestDialogObstacleReq && size == 5 + 5) log_own_talk(u32_at(packet + 5), packet[9] != 0);
    if (size < 5 + 8) return;
    if (op == kOpChangeBattleStateReq && size == 5 + 5) {
        const uint32_t actor = u32_at(packet + 5);
        std::lock_guard lock(g_mutex);
        if (packet[9] != 0 && g_loads.count(actor)) g_engaged[actor] = GetTickCount64();
        return;
    }
    if (op == kOpCurrentTargetChangeReq) {
        // An NPC our client runs picked us or the other player's copy.
        const uint32_t actor = u32_at(packet + 5), target = u32_at(packet + 9), own = capture_own_player_key();
        if ((own && target == own) || target == kPuppetPlayer) {
            std::lock_guard lock(g_mutex);
            if (g_loads.count(actor)) {
                g_at_us[actor] = GetTickCount64();
                learn_faction_locked(actor);
            }
        }
        return;
    }
    if (op == kOpDoFrameEventReq && size >= 5 + kFrameEventHead && packet[5] == 0x04) {
        // The target entries follow the head (0x203 B on 2976, 0x20A on
        // 3840) and their size changed with the build (665 B on 2976): any
        // u32 after the head that is our player or the other player's copy
        // counts, the attacker being an NPC of our world (g_loads).
        const uint32_t attacker = u32_at(packet + 6), own = capture_own_player_key();
        const uint8_t* p = packet + 5;
        const size_t n = size - 5;
        bool at_us = false;
        for (size_t i = kFrameEventHead; !at_us && i + 4 <= n; ++i) {
            const uint32_t t = u32_at(p + i);
            at_us = (own && t == own) || t == kPuppetPlayer;
        }
        if (at_us) {
            std::lock_guard lock(g_mutex);
            if (g_loads.count(attacker)) {
                g_engaged[attacker] = g_at_us[attacker] = GetTickCount64();
                learn_faction_locked(attacker);
            }
        }
        return;
    }
    const bool action = op == kOpStartActionReq && size == 5 + kStartActionReqSize;
    const bool rotate = op == kOpRotateActorReq && size == 5 + kRotateActorReqSize;
    if (!action && !rotate) return;
    const uint32_t key = u32_at(packet + 5);
    std::lock_guard lock(g_mutex);
    if (action && g_dying.count(key)) log_after_death(g_dying, key, "our enemy", Bytes(packet + 5, packet + size));
    // Copied already: relay it as it happens.
    if (auto sent = g_sent.find(key); sent != g_sent.end() && !(action && on_mount_locked(packet + 5))) {
        Bytes ev(2);
        std::memcpy(ev.data(), &op, 2);
        ev.insert(ev.end(), packet + 5, packet + size);
        Bytes body(ev.begin() + 2, ev.end());
        translate(body, key, sent->second);
        if (action) calm_pose_locked(body, key, g_people_sent.count(key) != 0, false);
        if (map_message_locked(op, body, sent->second)) {
            std::copy(body.begin(), body.end(), ev.begin() + 2);
            if (g_out_events.size() < 512) g_out_events.push_back({proto::EventKind::EnemyAct, std::move(ev)});
        }
    }
    if (!action || !g_loads.count(key)) return;
    if (const uint32_t next = u32_at(packet + 5 + 8); is_schedule_only(next)) log_own_clips_locked(key, next);
    auto& list = g_actions[key];
    list.emplace_back(packet + 5, packet + size);
    while (list.size() > kKeptActions) list.pop_front();
}

void enemy_set_auto(bool on) { g_auto = on; }
void enemy_set_linked(bool on) { g_linked = on; }
void enemy_set_relay_knocks(bool on) { g_relay_knocks = on; }

namespace {
bool zone_capable() { return g_relay_running.load() && g_auto.load(); }

proto::EnemyZoneMsg zone_answer_locked(bool capable) {
    proto::EnemyZoneMsg a;
    const PartnerZone& z = g_partner_zone;
    a.flags = static_cast<uint8_t>(proto::EnemyZoneMsg::kAnswer | (z.on && capable ? proto::EnemyZoneMsg::kOn : 0) |
                                   (z.dry ? proto::EnemyZoneMsg::kDryRun : 0) |
                                   (z.caution ? proto::EnemyZoneMsg::kCaution : 0));
    a.seq = z.seq;
    // What we relay: the guest's radius, or less when more than kZoneMax are in it.
    a.radius_m = std::clamp(std::min(z.radius, g_zone_radius), proto::kMinZoneRadius, proto::kMaxZoneRadius);
    g_answered_radius = a.radius_m;
    a.factions = g_learnt_factions;
    return a;
}
}  // namespace

proto::EnemyZoneMsg enemy_on_zone_request(const proto::EnemyZoneMsg& req) {
    const bool capable = zone_capable();
    bool was_relaying = false, relays = false;
    proto::EnemyZoneMsg answer;
    // The radius we relay, already in this first answer: the guest sweeps as
    // soon as it has it (a smaller one later left hidden natives nobody copied).
    std::optional<float> computed;
    if (req.on() && !req.dry_run()) {
        if (const auto me = my_position()) {
            const PartnerZone asked{true, false, req.caution(), req.radius_m, req.seq, req.people()};
            computed = pick_zone(asked, *me).radius;
        }
    }
    {
        std::lock_guard lock(g_mutex);
        const PartnerZone before = g_partner_zone;
        was_relaying = before.on && !before.dry;
        g_partner_zone = {req.on(), req.dry_run(), req.caution(), req.radius_m, req.seq, req.people()};
        if (!was_relaying) g_people_told.clear();
        // Without our position (loading) a zone already on keeps its smaller radius.
        const float radius = computed ? *computed : before.on ? std::min(g_zone_radius, req.radius_m) : req.radius_m;
        if (std::fabs(radius - g_zone_radius) >= 0.5f) {
            g_zone_radius = radius;
            g_zone_radius_ms = GetTickCount64();
        }
        relays = req.on() && !req.dry_run();
        answer = zone_answer_locked(capable);
        if (before.on != req.on() || before.dry != req.dry_run()) g_dry_zone_logged.clear();
    }
    g_answered_capable = capable;
    g_answered_learnt = answer.factions.size();
    g_answered_ms = GetTickCount64();
    log::info("Enemy relay: the guest's enemy zone {} (request {}, {:.0f} m{}{}): {}", req.on() ? "ON" : "off",
              req.seq, req.radius_m, req.dry_run() ? ", dry run" : "", req.caution() ? ", node events" : "",
              !req.on()      ? "back to copying only the enemies that fight"
              : !capable     ? "we do NOT relay (automatic copies off: Ctrl+F7, [coop] enemy_auto=1)"
              : relays       ? "copying every zone enemy"
                             : "only logging what we would copy");
    // Leaving the zone: its copies go (the guest removed them already).
    if (was_relaying && !relays) remove_sent();
    return answer;
}

std::optional<proto::EnemyZoneMsg> enemy_zone_update() {
    const bool capable = zone_capable();
    std::lock_guard lock(g_mutex);
    if (!g_partner_zone.on) return std::nullopt;
    const uint64_t now = GetTickCount64();
    const bool learnt_more = g_learnt_factions.size() != g_answered_learnt && now - g_answered_ms >= 5000;
    const float radius = std::clamp(std::min(g_partner_zone.radius, g_zone_radius), proto::kMinZoneRadius,
                                    proto::kMaxZoneRadius);
    const bool radius_changed = std::fabs(radius - g_answered_radius) >= 1.0f;
    if (capable == g_answered_capable && !learnt_more && !radius_changed) return std::nullopt;
    g_answered_capable = capable;
    g_answered_learnt = g_learnt_factions.size();
    g_answered_ms = now;
    return zone_answer_locked(capable);
}

void enemy_test_loop(void* stop) {
    g_relay_running = true;
    log::info("Enemy relay: Ctrl+F6 = copy the enemy you hit / the nearest, Ctrl+Shift+F6 = remove the copies, "
              "Ctrl+F7 = automatic (every enemy fighting you): {}",
              g_auto ? "ON from the start ([coop] enemy_auto=1)" : "off");
    bool was6 = false, was7 = false;
    uint64_t last_auto = 0;
    while (WaitForSingleObject(static_cast<HANDLE>(stop), 50) == WAIT_TIMEOUT) {
        const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool f6 = ctrl && (GetAsyncKeyState(VK_F6) & 0x8000);
        const bool f7 = ctrl && (GetAsyncKeyState(VK_F7) & 0x8000);
        if (f6 && !was6) {
            if (GetAsyncKeyState(VK_SHIFT) & 0x8000) remove_sent();
            else send_picked();
        }
        if (f7 && !was7) {
            g_auto = !g_auto.load();
            log::info("Enemy relay: automatic copies {}", g_auto ? "ON" : "OFF");
            if (!g_auto) remove_sent();
        }
        was6 = f6;
        was7 = f7;
        const uint64_t now = GetTickCount64();
        if (g_auto && g_linked && now - last_auto >= 500) {
            last_auto = now;
            auto_tick();
        }
    }
}

std::optional<std::pair<proto::RelKind, std::vector<uint8_t>>> enemy_take_outgoing() {
    std::lock_guard lock(g_mutex);
    if (g_outgoing.empty()) return std::nullopt;
    auto m = std::move(g_outgoing.front());
    g_outgoing.pop_front();
    return m;
}

std::vector<proto::GameEvent> enemy_take_actions() {
    std::lock_guard lock(g_mutex);
    std::vector<proto::GameEvent> out(std::make_move_iterator(g_out_events.begin()),
                                      std::make_move_iterator(g_out_events.end()));
    g_out_events.clear();
    return out;
}

std::vector<proto::GameEvent> enemy_host_tick() {
    std::vector<proto::GameEvent> out = enemy_take_actions();
    // What the guest says itself: while it rides, its copy here stays behind.
    auto guest = puppet_remote_position();
    if (!guest) guest = puppet_position();
    std::map<uint32_t, uint32_t> sent;
    {
        std::lock_guard lock(g_mutex);
        g_guest_at = guest;
        sent = g_sent;
    }
    // GetTickCount64 moves in steps of 15.6 ms: with it 66 ms came out as 78 or more.
    const uint64_t now = steady_now_ms();
    if (sent.empty() || now - g_last_sample_ms < kPosIntervalMs) return out;
    g_last_sample_ms = now;
    for (const auto& [key, copy] : sent) {
        // Of this one's own reading: with many enemies the sweep takes longer than a sample lasts.
        const uint64_t ts = capture_game_clock_ms();
        if (!ts) return out;
        proto::Vec3 at;
        proto::Quat turn;
        if (!game::actor_world_transform(key, at, turn)) continue;
        const proto::Vec3* pos = &at;
        const proto::Quat* rot = &turn;
        Sampled& last = g_sampled[key];
        const float dx = pos->x - last.pos.x, dy = pos->y - last.pos.y, dz = pos->z - last.pos.z;
        // A finisher made the copy vanish for a moment (live test): the
        // enemy is attached to the player then and its transform seems to
        // turn relative to him. Skip impossible jumps (the copy holds still)
        // and log the raw numbers to confirm.
        const float dt = std::max<float>(static_cast<float>(now - last.ms), 66.0f) / 1000.0f;
        if (move_parent::near_origin(&at.x) ||
            (last.has && dx * dx + dy * dy + dz * dz > (kMaxSpeed * dt) * (kMaxSpeed * dt) + 4.0f)) {
            if (last.jumps_logged++ < 12) {
                const auto me = my_position();
                log::info("Enemy relay: enemy 0x{:08X} read at ({:.1f}, {:.1f}, {:.1f}), {:.1f} m from its last "
                          "sample in {:.2f} s; skipped | you at ({:.1f}, {:.1f}, {:.1f}) | its last action's "
                          "parent 0x{:08X}",
                          key, pos->x, pos->y, pos->z, std::sqrt(dx * dx + dy * dy + dz * dz), dt,
                          me ? me->x : NAN, me ? me->y : NAN, me ? me->z : NAN, last_action_parent(key));
            }
            continue;
        }
        const bool moved = dx * dx + dy * dy + dz * dz > 0.05f * 0.05f;
        if (!moved && now - last.ms < kPosKeepAliveMs) continue;
        proto::Vec3 p = *pos;
        if (!moved) {
            // Standing still: the remote buffer still wants a sample every
            // second, and an identical one is ignored. 1 mm up or down.
            last.flip = !last.flip;
            p.y += last.flip ? 0.001f : -0.001f;
        } else {
            last.pos = *pos;
        }
        last.has = true;
        last.ms = now;
        enemy_pos::append(out, {copy, ts, {p.x, p.y, p.z, rot->x, rot->y, rot->z, rot->w}});
    }
    return out;
}

// ---- receiving side: the other player's mod may be modified, so nothing it
// sends is trusted (security review, docs/research/seguridad/seguridad-combate.md
// H2, H3, H7-H11). Network thread only.
namespace {

constexpr size_t kMaxLoadSize = 16 * 1024;     // enemy loads are 6.6-11 KB (enemigos-del-anfitrion.md §0)
constexpr size_t kMaxKeptCorpses = 32;         // copies the sender removed, kept for their loot (kLootKeepMs)
// Loaded + waiting. Never the limit with a sender like us: one refused here is not sent again.
constexpr size_t kMaxCopiesHere = kCopiesMax + people::kMax + kMaxKeptCorpses + 8;
constexpr float kMaxLoadDistance = 300.0f;     // a copy farther than this from us waits (not loaded yet)
constexpr uint64_t kCopyQuarantineMs = 10000;  // as the sender's kNetIdQuarantineMs
constexpr float kMaxWorldXZ = 1e6f, kMaxWorldY = 1e5f;

// At most `burst` at once, then `per_s` a second.
struct RateLimit {
    double burst, per_s;
    double tokens = 0;
    uint64_t at = 0;
    bool take(uint64_t now) {
        tokens = at ? std::min(burst, tokens + static_cast<double>(now - at) * per_s / 1000.0) : burst;
        at = now;
        if (tokens < 1.0) return false;
        tokens -= 1.0;
        return true;
    }
};
// Loads of copies: the sender's automatic mode sends up to 8 at once; 3 at
// once here (a player 11-29: 10 in 0.9 s, the crash came with the 5th), then 2 a
// second.
RateLimit g_load_rate{3.0, 2.0};

// Log lines the other side can trigger at will: the first 20, then 1 in 100.
bool log_turn(uint64_t& n) { return n++ < 20 || n % 100 == 0; }
uint64_t g_ride_dropped_logged = 0;
uint64_t g_first_action_logged = 0, g_refused_logged = 0, g_odd_control_logged = 0, g_bad_pos_logged = 0, g_removed_logged = 0,
         g_died_logged = 0, g_bad_hit_logged = 0;

std::deque<WaitingCopy> g_waiting;
std::map<uint32_t, uint64_t> g_removed_at;  // copy key -> when its copy here was removed
std::set<uint32_t> g_unshown;  // townsfolk copies loaded, ours still there until they stand

// Copies that went wrong here: 2 s after loading, far from the place their
// load gave (a player 11-28: 0xB01F0010 665 m off, 0xB01F0012 8.5 km off; good
// ones 30-72 m, their first Move puts them where the sender has them). The
// same enemy sent again (0xB01F0017, same variant, same place, same 8458 B
// load) crashed the game 300 ms after it went in. Such a copy is removed and
// that enemy (variant + place) is not loaded again this session.
constexpr float kBadJumpM = 300.0f;   // as kMaxLoadDistance: a copy that far is not a fight of ours
constexpr float kSameEnemyM = 5.0f;   // the same load's place, a few cm apart in practice
constexpr size_t kMaxBadEnemies = 64;
struct BadEnemy {
    uint32_t variant;
    proto::Vec3 at;
};
std::vector<BadEnemy> g_bad_enemies;
std::map<uint32_t, proto::Vec3> g_copy_place;  // copy key -> its load's place (where it was put)
std::set<uint32_t> g_dead_copies;              // copies whose death came (their place no longer counts)
uint64_t g_bad_logged = 0;

// A copy that reads on the way from the map origin to its place (copy_place.h)
// is looked at again every 2 s, at most kNotPlacedTries times, then kept.
constexpr uint64_t kReportAgainMs = 2000;
constexpr int kNotPlacedTries = 4;
uint64_t g_not_placed_logged = 0;

// Copies that we remove ourselves (went wrong, no action, not unpacked) go
// one at a time, kPacedRemoveMs apart: a player 11-29 22:33:55.613 two copies
// were removed in the same tick and the game faulted 230 ms later on another
// thread (exe+0x266F732 reading 0x28). A queued copy is out of every watch.
constexpr uint64_t kPacedRemoveMs = 500;
std::deque<uint32_t> g_remove_queue;
uint64_t g_last_paced_remove = 0;

// A copy's first actions go in right behind its load, and the game may not
// have made the actor yet: then they are lost and the copy stands with an
// action chart but nothing playing, which crashes the game a moment later
// (a player 11-28 0xB01F0017 and 11-29 21:40:30, 0xB01F0004/5: "pending 0" at
// their first update, every good copy had 1; exe+0x85F1D6 reading 0x116).
// Enemies in a fight send new actions all the time and recovered; idle zone
// enemies send almost none. So until its CC update shows an action, the copy's
// actions go in again (only once the game updates it, i.e. it exists), and a
// copy that still has none is removed and not loaded again.
struct ActionWatch {
    Bytes actions;          // its StartActionReqs as check_spawn passed them
    Bytes load;             // its load as it went in (for one dump per session)
    uint64_t loaded_at = 0; // GetTickCount64
    uint64_t next_at = 0;   // next re-send no earlier than this
    int resent = 0;
    bool seen = false;
};
std::map<uint32_t, ActionWatch> g_action_watch;
constexpr uint64_t kResendEveryMs = 600;
constexpr int kMaxResends = 4;
constexpr uint64_t kNoActionGiveUpMs = 4000;  // after its first update, with every re-send spent
constexpr uint64_t kNeverUpdatedMs = 10000;    // never updated by the game: it was not made
uint64_t g_resend_logged = 0, g_got_action_logged = 0, g_gave_up_logged = 0, g_unpack_logged = 0;
bool g_failed_dumped = false, g_good_dumped = false;

// The whole load in hex, 64 bytes a line: the first that the game could not
// unpack and the first that worked, once per session, to compare offline.
void dump_load(const char* what, uint32_t copy, const Bytes& load) {
    log::info("Enemy relay: load dump ({}) of copy 0x{:08X}: {} bytes. Please report these lines.", what, copy,
              load.size());
    static const char* kHex = "0123456789ABCDEF";
    for (size_t at = 0; at < load.size(); at += 64) {
        std::string line;
        for (size_t i = at; i < load.size() && i < at + 64; ++i) {
            line += kHex[load[i] >> 4];
            line += kHex[load[i] & 15];
        }
        log::info("Enemy relay: load dump 0x{:08X} +{:04X} {}", copy, at, line);
    }
}

// The game's "Actor unpackInformation failed" naming a copy (any thread, from
// the game error hook); acted on in enemy_tick.
std::mutex g_unpack_mutex;
std::vector<uint32_t> g_unpack_failed;

void mark_bad_enemy(uint32_t copy) {
    const auto v = g_copy_variant.find(copy);
    const auto place = g_copy_place.find(copy);
    if (v != g_copy_variant.end() && v->second && place != g_copy_place.end() && g_bad_enemies.size() < kMaxBadEnemies) {
        g_bad_enemies.push_back({v->second, place->second});
    }
}

bool is_bad_enemy(uint32_t variant, const proto::Vec3& at) {
    return std::any_of(g_bad_enemies.begin(), g_bad_enemies.end(), [&](const BadEnemy& b) {
        return b.variant == variant && distance(b.at, at) <= kSameEnemyM;
    });
}

bool sane_point(float x, float y, float z) {
    return std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && std::fabs(x) <= kMaxWorldXZ &&
           std::fabs(z) <= kMaxWorldXZ && std::fabs(y) <= kMaxWorldY;
}
// A rotation: a quaternion of length 0.9-1.1.
bool sane_rotation(float x, float y, float z, float w) {
    const float n2 = x * x + y * y + z * z + w * w;
    return std::isfinite(n2) && n2 >= 0.81f && n2 <= 1.21f;
}

// The load's last Transform, where puppet_spawn_enemy places the copy: scale
// (1,1,1) then an all-FF parent; position 28 B and rotation 16 B before it.
bool load_transform_ok(const Bytes& load) {
    static const uint8_t kMarker[20] = {0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x80, 0x3F, 0x00, 0x00,
                                        0x80, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    for (size_t i = load.size() - sizeof kMarker; i > 28; --i) {
        if (std::memcmp(load.data() + i, kMarker, sizeof kMarker) != 0) continue;
        float f[7];
        std::memcpy(f, load.data() + i - 28, sizeof f);
        return sane_point(f[0], f[1], f[2]) && sane_rotation(f[3], f[4], f[5], f[6]);
    }
    return true;  // none: puppet_spawn_enemy needs another place then
}

// The key fields of a message about `copy` may name only us, the other
// player's copy, this copy or another copy loaded here; anything else (an
// actor of ours, a client-local key) becomes "none" (H10).
bool allowed_key(uint32_t v, uint32_t copy, uint32_t own) {
    return v == 0 || v == 0xFFFFFFFFu || v == copy || v == kPuppetPlayer || (own && v == own) || g_copies.count(v);
}
void scrub_field(Bytes& v, size_t off, uint32_t copy, uint32_t own) {
    if (off + 4 > v.size()) return;
    const uint32_t k = u32_at(v.data() + off);
    if ((k & 0x80000000u) && !allowed_key(k, copy, own)) std::memset(v.data() + off, 0, 4);
}
// Fields that hold a key only now and then: other values stay.
void scrub_key_shaped(Bytes& v, size_t off, uint32_t copy, uint32_t own) {
    if (off + 4 > v.size()) return;
    const uint32_t k = u32_at(v.data() + off);
    if (keys::is_actor_key(k) && !allowed_key(k, copy, own)) std::memset(v.data() + off, 0, 4);
}
// A StartActionReq for `copy` as it came: a rider's, which its copy must not get. The sender leaves those out itself
// (on_mount_locked); this is for a mount it did not know.
bool rides(const uint8_t* a, uint32_t copy, uint32_t own) {
    const uint32_t parent = u32_at(a + off::kActionParent);
    return enemy_load::is_riding(puppet_is_ride_action(u32_at(a + 0x04)) || puppet_is_ride_action(u32_at(a + 0x08)) ||
                                     puppet_is_ride_action(u32_at(a + off::kActionLowerNew)),
                                 parent, allowed_key(parent, copy, own) || parent == proto::kSelfMarker);
}
// An enemy copy hangs from nothing (riders are not copied): no parent, not
// even our copy of the other player's horse.
void no_parent(Bytes& v, size_t off) {
    if (off + 8 <= v.size()) std::memset(v.data() + off, 0xFF, 8);
}
// Same fields as map_message_locked on the sending side.
void scrub_message(uint16_t op, Bytes& v, uint32_t copy, uint32_t own) {
    switch (op) {
        case kOpStartActionReq:
            no_parent(v, off::kActionParent);
            scrub_field(v, off::kActionTarget, copy, own);
            scrub_key_shaped(v, off::kActionKey, copy, own);
            break;
        case kOpRotateActorReq: no_parent(v, 0x54); break;
        case kOpVaryHPAck: scrub_field(v, 0x54, copy, own); break;
        case kOpNotifyHandleDeadAck: scrub_field(v, 0x04, copy, own); break;
        case kOpAttackTargetAck:
            // +0xBC/+0xCE hold the attacker in most blows, other data in some.
            scrub_field(v, 0x04, copy, own);
            scrub_key_shaped(v, 0xBC, copy, own), scrub_key_shaped(v, 0xCE, copy, own);
            break;
        case kOpApplyActionRestrictionAck: scrub_field(v, off::kAarSource, copy, own); break;
        case fx::kOpApplyBuff: scrub_field(v, hit_batch::kBuffSource, copy, own); break;
        default: break;
    }
}

// Our own barrier against a sender without the sanitiser (H2, H3, H9): the
// load must be ONE solo enemy record (a person or a shared boss, key = the copy, owner 0) that
// hangs from nothing and names no actor of ours, not even our player; its
// actions (at most kKeptActions) must all be of the copy itself. Fills `load`
// and `action`; false with `why` if it must not go in.
bool check_spawn(uint32_t copy, const Bytes& spawn, Bytes& load, Bytes& action, std::string& why,
                 bool* ride_wait = nullptr) {
    const uint32_t own = capture_own_player_key(), own_user = capture_own_user_key();
    if (!own) {
        why = "our own player is not known yet";
        return false;
    }
    const uint32_t n = u32_at(spawn.data() + 4);
    load.assign(spawn.begin() + 8, spawn.begin() + 8 + n);
    action.assign(spawn.begin() + 8 + n, spawn.end());
    // u16 len | u8 type | u32 key | u32 owner | ... | +0x14 control user | +0x18 variant
    uint16_t len = 0;
    std::memcpy(&len, load.data(), 2);
    const uint32_t key = u32_at(load.data() + 3), owner = u32_at(load.data() + 7);
    const auto head = enemy_load::read_head(load);
    if (static_cast<size_t>(len) + 2 != load.size() || !head || !enemy_load::may_be_copied(*head, story_shared()) ||
        key != copy || owner != 0 || head->variant == 0) {
        why = std::format("not one enemy record of the copy (length {}+2 of {}, type {}, key 0x{:08X}, owner 0x{:08X})",
                          len, load.size(), load[2], key, owner);
        return false;
    }
    // The control user (+0x14 = actor+0x90) is the sender's copy user, so the
    // copy is driven by the network (control mode 2). Never our own user: our
    // client would run its AI and report it to our server under that key.
    if (const uint32_t control = u32_at(load.data() + 0x14); control != kPuppetUser) {
        if (log_turn(g_odd_control_logged)) {
            log::info("Enemy relay: copy 0x{:08X} came with control user 0x{:08X}; set to 0x{:08X}", copy, control,
                      kPuppetUser);
        }
        std::memcpy(load.data() + 0x14, &kPuppetUser, 4);
    }
    const auto tail = parse_tail(load);
    if (!tail || tail->parent || !tail->children.empty() || !tail->hierarchy.empty()) {
        why = "it has a parent or children";
        return false;
    }
    if (const auto party = find_party(load, copy)) {
        why = std::format("it is in party 0x{:X} ({} members)", party->number, party->members);
        return false;
    }
    for (size_t i = 5; i + 4 <= load.size(); ++i) {
        const uint32_t k = u32_at(load.data() + i);
        if (!keys::is_actor_key(k) || k == copy || is_network_key(k)) continue;
        if (k == own || (own_user && k == own_user) || game::find_actor(k)) {
            why = std::format("it names our actor 0x{:08X} at +{}", k, i);
            return false;
        }
    }
    if (!load_transform_ok(load)) {
        why = "its position or rotation is not a place in the world";
        return false;
    }
    // The sender's kSelfMarker (its copy of us, e.g. in an aggro entry) means
    // our own player, as before the review: only it may name us, and only
    // after the barrier above refused our key written in directly.
    replace_all(load, proto::kSelfMarker, own);
    if (action.size() % kStartActionReqSize != 0 || action.size() > kKeptActions * kStartActionReqSize) {
        why = std::format("{} bytes of actions", action.size());
        return false;
    }
    // 12-09: a riding action needs the mount, which a copy never has (the game reads it: exe+0xBDC6F4).
    // 0.5.96: newest one riding -> it waits for one on foot; older riding ones are left out.
    std::vector<bool> riding, keep;
    for (size_t at = 0; at < action.size(); at += kStartActionReqSize) {
        riding.push_back(rides(action.data() + at, copy, own));
    }
    if (enemy_load::ride_filter(riding, keep) == enemy_load::RideFilter::Wait) {
        why = "it is riding (its actions need the mount)";
        if (ride_wait) *ride_wait = true;
        return false;
    }
    Bytes on_foot;
    for (size_t at = 0, i = 0; at < action.size(); at += kStartActionReqSize, ++i) {
        if (keep[i]) on_foot.insert(on_foot.end(), action.begin() + static_cast<ptrdiff_t>(at),
                                    action.begin() + static_cast<ptrdiff_t>(at + kStartActionReqSize));
    }
    action.swap(on_foot);
    if (action.empty()) {
        why = "it has no action on foot";
        if (ride_wait) *ride_wait = true;
        return false;
    }
    for (size_t at = 0; at < action.size(); at += kStartActionReqSize) {
        Bytes one(action.begin() + static_cast<ptrdiff_t>(at),
                  action.begin() + static_cast<ptrdiff_t>(at + kStartActionReqSize));
        if (u32_at(one.data()) != copy) {
            why = std::format("its action {} is of actor 0x{:08X}", at / kStartActionReqSize, u32_at(one.data()));
            return false;
        }
        replace_all(one, proto::kSelfMarker, own);  // its target may be us
        scrub_message(kOpStartActionReq, one, copy, own);
        for (size_t i = 4; i + 4 <= one.size(); ++i) {
            const uint32_t k = u32_at(one.data() + i);
            if (!keys::is_actor_key(k) || k == copy || is_network_key(k)) continue;
            if (k == own && (i == off::kActionTarget || i == off::kActionKey)) continue;
            if (k == own || (own_user && k == own_user) || game::find_actor(k)) {
                why = std::format("its action {} names our actor 0x{:08X} at +{}", at / kStartActionReqSize, k, i);
                return false;
            }
        }
        std::copy(one.begin(), one.end(), action.begin() + static_cast<ptrdiff_t>(at));
    }
    return true;
}

std::optional<proto::Vec3> spawn_place(const Bytes& spawn);

// Nobody will see this copy: ours stands there again, and too many of them end the hiding.
void copy_failed(const WaitingCopy& w) {
    static uint64_t logged = 0;
    if (!suppress_is_person_copy(w.copy)) suppress_copy_placed(false);  // the breaker counts enemies
    const bool ours = suppress_ours_back(w.copy, w.load());
    if (!w.dead.empty()) suppress_copy_died(w.copy, w.load());  // it died while waiting: its camp stays hidden
    if (log_turn(logged)) {
        log::info("Enemy relay: copy 0x{:08X} failed: {}", w.copy,
                  ours ? "our own enemy of the same spawn comes back" : "we have none of the same spawn");
    }
}
void copy_failed(uint32_t copy) {
    const auto here = g_copies.find(copy);
    if (here == g_copies.end() || std::count(g_remove_queue.begin(), g_remove_queue.end(), copy)) return;  // it did
    copy_failed(here->second);
}

// [coop] copy_poses: puts back the schedule that the sender cut from a person's load, under our own game's number for
// its stage (`own`; 0: we have loaded nobody of it). Returns the sender's number, 0: load unchanged.
// shortcut: somebody our game never loaded keeps standing (the "clips:" lines say how many).
uint32_t give_schedule(Bytes& load, uint64_t identity, uint32_t& own) {
    own = 0;
    if (!g_copy_poses || load.size() < 0x1C || load[2] != 3 ||
        enemy_load::is_excluded_variant(u32_at(load.data() + 0x18))) {
        return 0;
    }
    own = suppress_own_stage(identity);
    return own ? enemy_load::restore_schedule(load, identity, own) : 0;
}

// 0.5.96: riders put back to wait for an action on foot (appended to g_waiting after load_waiting's loop).
std::vector<WaitingCopy> g_ride_requeue;
uint32_t g_ride_waits = 0;

void load_copy(WaitingCopy& w) {
    Bytes load, action;
    std::string why;
    bool ride_wait = false;
    if (!check_spawn(w.copy, w.spawn, load, action, why, &ride_wait)) {
        if (ride_wait && w.spawn.size() >= 8) {
            // Its actions go; enemy_on_event puts its next StartAction behind its load (vetted again here).
            const size_t n = u32_at(w.spawn.data() + 4);
            if (8 + n <= w.spawn.size()) {
                w.spawn.resize(8 + n);
                if (g_ride_waits++ < 10) {
                    log::info("Enemy relay: copy 0x{:08X} rides (no mount copy here): it waits and loads with its "
                              "next action on foot", w.copy);
                }
                w.hid_ours_ms = 0;  // ours comes back while it waits (load_waiting)
                g_ride_requeue.push_back(std::move(w));
                return;
            }
        }
        if (log_turn(g_refused_logged)) log::warn("Enemy relay: copy 0x{:08X} refused: {}", w.copy, why);
        copy_failed(w);
        return;
    }
    const uint32_t variant = u32_at(load.data() + 0x18);
    const auto place = spawn_place(w.spawn);
    if (place && is_bad_enemy(variant, *place)) {
        if (log_turn(g_bad_logged)) {
            log::warn("Enemy relay: copy 0x{:08X} refused: this enemy (variant {}, at {:.1f}, {:.1f}, {:.1f}) went "
                      "wrong here before",
                      w.copy, variant, place->x, place->y, place->z);
        }
        suppress_ours_back(w.copy, w.load());  // it counted as failed the first time
        if (!w.dead.empty()) suppress_copy_died(w.copy, w.load());
        return;
    }
    // With its schedule back the game ties it to the schedule's slot, if that is free, and hands it the clips (exe
    // 4090: 0x552620 writes the slot's actor only if it is 0, else gives nothing; 0xB98DE0 frees it as one leaves).
    uint32_t own_stage = 0;
    const uint32_t their_stage = give_schedule(load, w.identity, own_stage);
    w.scheduled = their_stage != 0;
    w.schedule_note.clear();
    if (w.scheduled) {
        w.schedule_note = std::format(", schedule given back (our stage 0x{:08X}, theirs 0x{:08X}, ours {})", own_stage,
                                      their_stage, suppress_own_loaded(w.identity) ? "still in the game" : "out");
    } else if (g_copy_poses && enemy_load::identity_kind(w.identity) == enemy_load::OriginKind::Schedule) {
        w.schedule_note = own_stage ? ", schedule not given back (its load has no place for it)"
                                    : ", schedule not given back (we have loaded nobody of it, or it is no plain person)";
    }
    Bytes actions = action, sent_load = load;
    if (!puppet_spawn_enemy(w.copy, std::move(load), std::move(action), w.pos)) return copy_failed(w);
    {
        ActionWatch watch;
        watch.actions = std::move(actions);
        watch.load = std::move(sent_load);
        watch.loaded_at = now_ms();
        watch.next_at = watch.loaded_at + kResendEveryMs;
        g_action_watch[w.copy] = std::move(watch);
    }
    g_copy_variant[w.copy] = variant;
    if (place) g_copy_place[w.copy] = *place;
    g_report_due[w.copy] = now_ms() + 2000;
    const bool person = suppress_is_person_copy(w.copy);
    puppet_minimap_set_peaceful(w.copy, person && !w.after_us);  // set for every copy: its key was another's before
    if (person) g_unshown.insert(w.copy);                        // ours goes only once this one stands there (show_tick)
    else suppress_copy_shown(w.copy, w.load());
    const Bytes hp = w.hp, dead = w.dead;  // enemy_on_state keeps the last HP
    const uint64_t delay = w.state_delay_ms;
    {
        std::lock_guard lock(g_copies_keys);
        g_copies[w.copy] = std::move(w);
    }
    if (!hp.empty()) enemy_on_state(hp, delay);
    if (!dead.empty()) enemy_on_state(dead, delay);
}

// Why this copy may not be shown now (enemy_twin::copy_waits), nullptr if it may.
const char* must_wait(const WaitingCopy& w) {
    const uint32_t variant = u32_at(w.load().data() + 0x18);
    const bool boss = enemy_load::is_excluded_variant(variant);
    return enemy_twin::copy_waits(boss, story_shared(), boss && boss_own_here(variant),
                                  !boss && suppress_own_stays(w.copy, w.load()));
}
constexpr uint64_t kLookAgainMs = 1000;
constexpr uint64_t kIdleWaitMs = 8000;  // the host sends a copy's actions as they happen; an enemy at rest has few
constexpr uint64_t kOursOutMs = 1000;    // ours is told to go: its removal is in the game a moment later
constexpr uint64_t kOursGoesMs = 4000;   // and this long for the sweep to take it at all
uint64_t g_wait_logged = 0;
constexpr uint64_t kLongWaitMs = 10000;

// Loads the copies whose turn came: we are in the world, the key's previous
// copy went 10 s ago or more (its removal may still be on its way, as the
// sender also assumes), and at most 8 at once then 2 a second, so a flood
// cannot load hundreds of actors in one go (H8).
// The actions an EnemySpawn carries behind its load (0 if malformed).
size_t spawn_actions(const Bytes& spawn) {
    if (spawn.size() < 8) return 0;
    const size_t n = u32_at(spawn.data() + 4);
    return n <= spawn.size() - 8 ? (spawn.size() - 8 - n) / kStartActionReqSize : 0;
}

// An enemy's StartActionReq names who it is after: the sender's copy of us, for one that fights us.
bool aims_at_us(const uint8_t* action) { return u32_at(action + off::kActionTarget) == proto::kSelfMarker; }

// Where an EnemySpawn's load puts its copy (its last Transform), if it has one.
std::optional<proto::Vec3> spawn_place(const Bytes& spawn) {
    static const uint8_t kMarker[20] = {0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x80, 0x3F, 0x00, 0x00,
                                        0x80, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (spawn.size() < 8 + 64) return std::nullopt;
    const size_t n = u32_at(spawn.data() + 4);
    if (n < 64 || n > spawn.size() - 8) return std::nullopt;
    const uint8_t* load = spawn.data() + 8;
    for (size_t i = n - sizeof kMarker; i > 28; --i) {
        if (std::memcmp(load + i, kMarker, sizeof kMarker) != 0) continue;
        float f[3];
        std::memcpy(f, load + i - 28, sizeof f);
        if (!sane_point(f[0], f[1], f[2])) return std::nullopt;
        return proto::Vec3{f[0], f[1], f[2]};
    }
    return std::nullopt;
}

// Where the enemy stood when it was sent: its newest action says (send_enemy); else its load.
std::optional<proto::Vec3> spawn_now(const Bytes& spawn) {
    if (spawn_actions(spawn)) {
        const Bytes newest(spawn.end() - static_cast<ptrdiff_t>(kStartActionReqSize), spawn.end());
        float p[3], q[4];
        if (enemy_copy::shown(newest, kActionMoveData, p, q) && sane_point(p[0], p[1], p[2])) {
            return proto::Vec3{p[0], p[1], p[2]};
        }
    }
    return spawn_place(spawn);
}

// Not before this client's game clock is trusted (the copy's first actions
// are stamped with it), not a copy far from us (one sent while we were
// loading or travelling, 7 Oct: 18 loaded 1.2 km away), and never one with
// no action: an actor whose action layer has nothing playing crashes the
// game (the horse, caballo-coop.md §9; Shadow crashed 2.3 s after 16 enemy
// copies came with "0 recent actions", 7 Oct 17:46:35). It waits for its
// first relayed StartAction (enemy_on_event).
void load_waiting() {
    if (g_waiting.empty()) return;
    const uint64_t now = now_ms();
    // The other waiting lines share one cap that a camp fills (31 Dec: four never loaded, and no line says why).
    // Enemies only, here and on their removal: a town's people would fill these caps too.
    for (WaitingCopy& w : g_waiting) {
        if (now - w.came_ms < kLongWaitMs || w.told == w.held_by || suppress_is_person_copy(w.copy)) continue;
        w.told = w.held_by;
        if (static int lines = 0; lines++ < 300) {
            log::info("Enemy relay: copy 0x{:08X} \"{}\" still waits after {} s, for {}", w.copy,
                      enemy_load::name(w.load()), (now - w.came_ms) / 1000, w.held_by);
        }
    }
    const auto all_wait = [](const char* why) {
        for (WaitingCopy& w : g_waiting) w.held_by = why;
    };
    if (!capture_game_clock_decided() || !capture_game_clock_ms()) return all_wait("the game's clock");
    const auto me = my_position();
    if (!me) return all_wait("our own place");
    // Loading (the tunnel walk into the world): our actor is parked at
    // (0, 1000, 0) (both of Shadow's crashes, 7 Oct).
    if (std::fabs(me->x) < 50.0f && std::fabs(me->z) < 50.0f && std::fabs(me->y - 1000.0f) < 50.0f) {
        return all_wait("our loading");
    }
    std::stable_sort(g_waiting.begin(), g_waiting.end(), [&](const WaitingCopy& a, const WaitingCopy& b) {
        // Townsfolk after every enemy.
        return std::pair(suppress_is_person_copy(a.copy), load_turn(a.after_us, a.pos, *me)) <
               std::pair(suppress_is_person_copy(b.copy), load_turn(b.after_us, b.pos, *me));
    });
    for (auto it = g_waiting.begin(); it != g_waiting.end();) {
        if (it->pos && enemy_load::flat_distance(*it->pos, *me) > kMaxLoadDistance) {
            // None should, with both of us together: who is wrong, the copy's place or ours (31 Dec: ours, riding).
            if (static int told = 0; std::strcmp(it->held_by, "the distance") != 0 && told++ < 20) {
                log::info("Enemy relay: copy 0x{:08X} waits for the distance: it is at ({:.0f}, {:.0f}), we are at "
                          "({:.0f}, {:.0f}), {} waiting", it->copy, it->pos->x, it->pos->z, me->x, me->z,
                          g_waiting.size());
            }
            it->held_by = "the distance";
            ++it;
            continue;
        }
        if (!spawn_actions(it->spawn)) {
            it->held_by = "its first action";
            if (!it->idle_since_ms) it->idle_since_ms = now;
            if (!it->ours_back && it->dead.empty() && now - it->idle_since_ms >= kIdleWaitMs) {
                it->ours_back = true;  // not a failure: a rider may wait for minutes, and hides ours again once it loads
                const bool ours = suppress_ours_back(it->copy, it->load());
                if (log_turn(g_wait_logged)) {
                    log::info("Enemy relay: copy 0x{:08X} \"{}\" has had no action to load with for {} s{}", it->copy,
                              enemy_load::name(it->load()), kIdleWaitMs / 1000,
                              ours ? "; ours comes back meanwhile" : "");
                }
            }
            ++it;
            continue;
        }
        if (auto r = g_removed_at.find(it->copy); r != g_removed_at.end()) {
            if (now - r->second < kCopyQuarantineMs) {
                it->held_by = "the removal of its last copy";
                ++it;
                continue;
            }
            g_removed_at.erase(r);
        }
        if (now < it->look_again_ms) {
            ++it;
            continue;
        }
        if (const char* why = must_wait(*it)) {
            if (!it->dead.empty()) {  // it died meanwhile: nothing to see any more
                suppress_copy_died(it->copy, it->load());
                it = g_waiting.erase(it);
                continue;
            }
            if (!it->look_again_ms && log_turn(g_wait_logged)) {
                log::info("Enemy relay: copy 0x{:08X} \"{}\" waits: {}", it->copy, enemy_load::name(it->load()), why);
            }
            it->look_again_ms = now + kLookAgainMs;
            it->held_by = why;
            ++it;
            continue;
        }
        // The slot gives its clips only while it is free, and our own of the same holds it: ours goes first (the sweep,
        // on this thread), then the copy loads. Still there after kOursGoesMs (in our hands, talking), it loads without.
        if (!it->hid_ours_ms) {
            if (!g_load_rate.take(now)) {
                it->held_by = "its turn";
                ++it;
                continue;
            }
            Bytes probe(it->load().begin(), it->load().end());
            uint32_t own_stage = 0;
            if (it->dead.empty() && give_schedule(probe, it->identity, own_stage) && suppress_own_loaded(it->identity)) {
                it->hid_ours_ms = now;
                suppress_copy_shown(it->copy, it->load());
            }
        }
        if (it->hid_ours_ms && (now - it->hid_ours_ms < kOursOutMs ||
                                (now - it->hid_ours_ms < kOursGoesMs && suppress_own_loaded(it->identity)))) {
            it->held_by = "ours to go";
            ++it;
            continue;
        }
        WaitingCopy w = std::move(*it);
        it = g_waiting.erase(it);
        if (now - w.came_ms > 2000 && log_turn(g_wait_logged)) {
            log::info("Enemy relay: copy 0x{:08X} loads {:.1f} s after it came; it waited for {}", w.copy,
                      static_cast<double>(now - w.came_ms) / 1000.0, w.held_by);
        }
        load_copy(w);
    }
    for (WaitingCopy& w : g_ride_requeue) g_waiting.push_back(std::move(w));
    g_ride_requeue.clear();
}

void note_removed(uint32_t copy) {
    const uint64_t now = now_ms();
    if (g_removed_at.size() > 512) {
        std::erase_if(g_removed_at, [&](const auto& r) { return now - r.second >= kCopyQuarantineMs; });
    }
    g_removed_at[copy] = now;
}

// The death goes in this much later than what came with it, so its hit goes in first, as on the host's game (the
// host sends both in one loop, the reliable death first). The death's action is sent later still: the host's game picks
// it after the death.
// shortcut: a hit that arrives more than this after its death goes in after it (the "hit on copy" line says so); one
// ordered stream for both needs a protocol bump.
constexpr uint64_t kDeathAfterHitMs = 10;

// The other side's hit (or restriction) on a copy here, its keys already ours. A hit leaves a line of what the game
// was given. For our own blows the mod wrote the push and the attacker's side itself (guest_hits.cpp), so those two
// only show what arrived; the other player's are their game's own. Ours are counted apart: theirs never use up our lines.
uint64_t g_our_hits_logged = 0, g_their_hits_logged = 0;
void inject_hit(uint16_t op, const Bytes& m, uint64_t delay_ms) {
    puppet_inject_s2c(op, m, delay_ms);  // in step with its actions
    if (op != kOpAttackTargetAck || !hit_batch::is_attack_target(m.data(), m.size())) return;
    const uint32_t copy = u32_at(m.data()), attacker = u32_at(m.data() + 4);
    const bool ours = attacker == capture_own_player_key();
    uint64_t& n = ours ? g_our_hits_logged : g_their_hits_logged;
    if (n++ >= 80 && n % 50) return;
    std::string order;
    if (const auto d = g_copy_death.find(copy); d != g_copy_death.end()) {
        const auto left = static_cast<int64_t>(d->second.due) - static_cast<int64_t>(steady_now_ms() + delay_ms);
        order = left > 0 ? std::format(", goes in {} ms before its death", left) : std::string(", goes in AFTER its death");
    }
    const auto push = hit_batch::vec3_at(m, hit_batch::kAtaPush);
    const auto from = hit_batch::vec3_at(m, hit_batch::kAtaOrigin), at = hit_batch::vec3_at(m, hit_batch::kAtaTargetPos);
    float angle = 0, yaw = 0, knock = 0;
    proto::Quat rot2;
    std::memcpy(&angle, m.data() + hit_batch::kAtaAngle, 4);
    std::memcpy(&yaw, m.data() + hit_batch::kAtaYaw, 4);
    std::memcpy(&knock, m.data() + hit_batch::kAtaKnock, 4);
    std::memcpy(&rot2, m.data() + hit_batch::kAtaRot2, sizeof rot2);
    log::info("Enemy relay: hit on copy 0x{:08X} from 0x{:08X}{}: push ({:.2f}, {:.2f}), attacker side ({:.2f}, {:.2f}), "
              "angle {:.2f}, turn {} yaw {:.2f}, flags 0x{:02X}, +0x41 {:.2f}, +0xB3 yaw {:.2f}, attack 0x{:08X}, levels {}/{}/{}{}",
              copy, attacker, ours ? " (us)" : "", push.x, push.z, from.x - at.x, from.z - at.z, angle,
              m[hit_batch::kAtaYawSet], yaw, m[hit_batch::kAtaFlags], knock, hit_batch::yaw_of(rot2),
              u32_at(m.data() + hit_batch::kAtaHash), m[0x65], m[0x66], m[0x6C], order);
}

// The game would read through a missing one and crash.
bool has_restriction_slot(uint32_t key) {
    const auto actor = game::find_actor(key);
    const auto comps = actor ? game::read_ptr(*actor + off::kActor_ComponentTable) : std::nullopt;
    const auto control = comps ? game::read_ptr(*comps + off::kComponents_CharacterControl) : std::nullopt;
    return control && game::read_ptr(*control + off::kControl_RestrictionSlot);
}

// Their knock buff on a copy here, its keys already ours ([coop] relay_knocks). The restriction alone ends where it
// starts (pieza4-tambaleo.md §1.2): the buff gives it its time.
void inject_knock(Bytes& m, int64_t ts_shift_ms, uint64_t delay_ms) {
    if (!g_relay_knocks) return;
    static RateLimit rate{20.0, 10.0};
    static uint32_t given = 0, left_out = 0;
    const uint32_t copy = u32_at(m.data()), id = u32_at(m.data() + hit_batch::kBuffId);
    if (!hit_batch::clean_knock_buff(m, copy) || !has_restriction_slot(copy) || !rate.take(GetTickCount64())) {
        if (left_out++ < 10 || left_out % 100 == 0) {
            log::info("Enemy relay: knock buff {} for copy 0x{:08X} left out ({} so far): {}", id, copy, left_out,
                      hex_of(m, 0, m.size()));
        }
        return;
    }
    if (const uint64_t clock = capture_game_clock_ms()) fx::shift_buff_clocks(m, ts_shift_ms, clock + delay_ms);
    puppet_inject_s2c(fx::kOpApplyBuff, m, delay_ms);  // behind its restriction, as the game sends them
    if (given++ < 80 || given % 50 == 0) {
        log::info("Enemy relay: knock buff {} from 0x{:08X} given to copy 0x{:08X} ({} so far)", id,
                  u32_at(m.data() + hit_batch::kBuffSource), copy, given);
    }
}

}  // namespace

bool enemy_copy_loaded(uint32_t copy) { return g_copies.count(copy) != 0; }

std::vector<uint32_t> enemy_copies_here() {
    std::lock_guard lock(g_copies_keys);
    std::vector<uint32_t> keys;
    for (const auto& [copy, w] : g_copies) keys.push_back(copy);
    return keys;
}

std::vector<std::string> enemy_mark_lines() {
    std::map<uint32_t, uint32_t> sent;  // our NPC -> the copy they were told of
    std::set<uint32_t> sent_people;
    {
        std::lock_guard lock(g_mutex);
        sent = g_sent;
        sent_people = g_people_sent;
    }
    const auto item = [](const char* what, uint32_t copy, bool person, const std::optional<proto::Vec3>& p) {
        return std::format("{} {:04X}{} {}", what, copy & 0xFFFF, person ? " person" : "",
                           p ? std::format("({:.0f}, {:.0f}, {:.0f})", p->x, p->y, p->z) : std::string("(no place)"));
    };
    // By copy number, so that the other log's "sent" list runs in the order of this one's "here", and back.
    std::multimap<uint32_t, std::string> theirs, ours;
    size_t people = 0;
    for (const auto& [copy, w] : g_copies) {
        const bool person = suppress_is_person_copy(copy);
        people += person;
        theirs.emplace(copy, item("here", copy, person, game::actor_world_position(copy)));
    }
    for (const WaitingCopy& w : g_waiting) {
        theirs.emplace(w.copy, item("waits", w.copy, suppress_is_person_copy(w.copy), w.pos) + " for " + w.held_by);
    }
    for (const auto& [key, copy] : sent) {
        ours.emplace(copy, item("sent", copy, sent_people.count(key) != 0, game::actor_world_position(key)));
    }

    std::vector<std::string> out{std::format(
        "copies: of theirs here {} ({} of them people), waiting to load {} | of ours sent to them {} ({} people)",
        g_copies.size(), people, g_waiting.size(), sent.size(), sent_people.size())};
    for (const auto* list : {&theirs, &ours}) {
        size_t i = 0;
        for (const auto& [copy, text] : *list) {
            if (i++ % 4 == 0) out.push_back("copies: " + text);
            else out.back() += " | " + text;
        }
    }
    return out;
}

void enemy_on_event(const proto::GameEvent& ev, int64_t ts_shift_ms, uint64_t delay_ms) {
    if (ev.payload.size() < 4) return;
    if (ev.kind == proto::EventKind::EnemyPos) {
        for (const auto& s : enemy_pos::decode(ev.payload)) {
            const auto& f = s.at;
            if (!g_copies.count(s.copy)) {
                // Waiting: where it is now decides when it may load, and where.
                if (!sane_point(f[0], f[1], f[2]) || move_parent::near_origin(f.data())) continue;
                for (WaitingCopy& w : g_waiting) {
                    if (w.copy == s.copy) w.pos = proto::Vec3{f[0], f[1], f[2]};
                }
                continue;
            }
            // NaN, 1e30 or a non-rotation would reach the client's physics (H9).
            if (!sane_point(f[0], f[1], f[2]) || move_parent::near_origin(f.data()) ||
                !sane_rotation(f[3], f[4], f[5], f[6])) {
                if (log_turn(g_bad_pos_logged)) {
                    log::warn("Enemy relay: impossible position for copy 0x{:08X} dropped", s.copy);
                }
                continue;
            }
            if (g_unshown.count(s.copy)) g_copies[s.copy].pos = proto::Vec3{f[0], f[1], f[2]};
            const float inv = 1.0f / std::sqrt(f[3] * f[3] + f[4] * f[4] + f[5] * f[5] + f[6] * f[6]);
            proto::Vec3 at{f[0], f[1], f[2]};
            proto::Quat turn{f[3] * inv, f[4] * inv, f[5] * inv, f[6] * inv};
            stay_for_talk(s.copy, at, turn);
            puppet_enemy_move(s.copy, s.ts, at, turn, ts_shift_ms, delay_ms);
        }
    } else if (ev.kind == proto::EventKind::EnemyAct) {
        uint16_t op = 0;
        std::memcpy(&op, ev.payload.data(), 2);
        Bytes req(ev.payload.begin() + 2, ev.payload.end());
        if (!valid_size(op, req.size())) return;
        // A hit cut short, or with an accessor we do not know: the game would read past its end.
        if (op == kOpAttackTargetAck && !hit_batch::is_attack_target(req.data(), req.size())) {
            if (log_turn(g_bad_hit_logged)) log::warn("Enemy relay: a hit of {} B not laid out as ours; dropped", req.size());
            return;
        }
        if (op == kOpStartActionReq && !g_copies.count(u32_at(req.data()))) {
            for (WaitingCopy& w : g_waiting) {
                if (w.copy == u32_at(req.data()) && aims_at_us(req.data())) w.after_us = true;
            }
            // A waiting copy that came with no action: this one goes behind its
            // load, as if sent with it (check_spawn vets it); then it may load.
            // 0.5.96: a waiting rider's riding actions don't load it (it waits for one on foot).
            if (rides(req.data(), u32_at(req.data()), capture_own_player_key())) return;
            for (WaitingCopy& w : g_waiting) {
                if (w.copy != u32_at(req.data()) || spawn_actions(w.spawn)) continue;
                w.spawn.insert(w.spawn.end(), req.begin(), req.end());
                if (log_turn(g_first_action_logged)) {
                    log::info("Enemy relay: copy 0x{:08X} came with no action; loading it with its first one", w.copy);
                }
                load_waiting();
                break;
            }
            return;
        }
        if (!g_copies.count(u32_at(req.data())) || !untranslate(req)) return;
        // 12-09 (LA Luka + Alice): a mounted NPC's riding action (lower 0x26107D3C) on its copy, which has no
        // horse here: the game read the missing mount (exe+0xBDC6F4 reading 0x4). Its copy keeps its last action.
        if (op == kOpStartActionReq && rides(req.data(), u32_at(req.data()), capture_own_player_key())) {
            if (log_turn(g_ride_dropped_logged))
                log::info("Enemy relay: riding action of copy 0x{:08X} left out (no mount copy here)", u32_at(req.data()));
            return;
        }
        if (op == kOpStartActionReq && u32_at(req.data() + off::kActionTarget) == capture_own_player_key()) {
            puppet_minimap_set_peaceful(u32_at(req.data()), false);  // it turned on us
        }
        scrub_message(op, req, u32_at(req.data()), capture_own_player_key());
        if (op == kOpAttackTargetAck || op == kOpApplyActionRestrictionAck) {
            inject_hit(op, req, delay_ms);  // hit reaction, in step with its actions
        } else if (op == fx::kOpApplyBuff) {
            inject_knock(req, ts_shift_ms, delay_ms);
        } else if (u32_at(req.data()) == g_stay.copy && suppress_talk_holds(g_stay.copy)) {
            // Their actions and turns would move it off us: an action also says where its actor stands.
            if (op == kOpStartActionReq) g_stay.action = req;
        } else {
            if (op == kOpStartActionReq && u32_at(req.data()) == g_stay.copy) g_stay.action.clear();  // a newer one
            if (op == kOpStartActionReq) log_after_death(g_copy_death, u32_at(req.data()), "copy", req);
            puppet_enemy_action(op, req, ts_shift_ms, delay_ms);
        }
    }
}

void enemy_set_receive_enabled(bool on) { g_receive_enabled = on; }

namespace {
// Dead copies whose loot is still ours to take: removed when looted or after
// kLootKeepMs (the sender's removal waits; 7 Oct night: the host's respawn
// took 3 corpses before the guest could loot them).
constexpr uint64_t kLootKeepMs = 120000;
std::map<uint32_t, uint64_t> g_kept_corpses;  // copy -> when its removal came

void remove_copy_now(uint32_t copy, bool by_host = true) {
    g_kept_corpses.erase(copy);
    g_action_watch.erase(copy);
    horse_diag_forget_copy(copy);
    const auto here = g_copies.find(copy);
    if (here == g_copies.end()) return;
    suppress_copy_gone(copy, by_host && !here->second.back);
    g_unshown.erase(copy);
    puppet_minimap_set_peaceful(copy, false);
    {
        std::lock_guard lock(g_copies_keys);
        g_copies.erase(here);
    }
    g_copy_variant.erase(copy);
    g_copy_place.erase(copy);
    g_dead_copies.erase(copy);
    g_copy_death.erase(copy);
    if (g_stay.copy == copy) g_stay = {};
    loot_forget_copy(copy);
    g_report_due.erase(copy);
    g_report_tries.erase(copy);
    std::erase(g_remove_queue, copy);
    note_removed(copy);
    puppet_remove_actor(copy);
    // More than the others: with 20, no removal after the first camp was written (31 Dec).
    if (g_removed_logged++ < 500 || g_removed_logged % 100 == 0) {
        log::info("Enemy relay: enemy copy 0x{:08X} removed{}", copy, by_host ? "" : " by us");
    }
}

// Queues a copy of ours to remove (see kPacedRemoveMs); it stops being watched now.
void remove_copy_paced(uint32_t copy) {
    if (!g_copies.count(copy)) return;
    if (std::find(g_remove_queue.begin(), g_remove_queue.end(), copy) != g_remove_queue.end()) return;
    g_action_watch.erase(copy);
    g_unshown.erase(copy);  // with no watch it would read as standing, and ours be hidden behind it
    g_report_due.erase(copy);
    g_report_tries.erase(copy);
    g_remove_queue.push_back(copy);
}

void remove_paced_tick() {
    const uint64_t now = now_ms();
    while (!g_remove_queue.empty() && now - g_last_paced_remove >= kPacedRemoveMs) {
        const uint32_t copy = g_remove_queue.front();
        g_remove_queue.pop_front();
        const auto here = g_copies.find(copy);
        if (here == g_copies.end()) continue;  // gone already (the sender removed it): no wait
        g_last_paced_remove = now;
        WaitingCopy again;
        if (here->second.back) again = here->second;
        remove_copy_now(copy, false);  // our own removal: the host's copy lives on
        if (again.back) {
            again.back = false;
            again.hid_ours_ms = 0;
            again.came_ms = now, again.told = nullptr;  // a new wait
            g_waiting.push_back(std::move(again));
        }
    }
}

// Ours came after the copy (our own quest or boss started), or bosses are not shared any more: the copy goes
// back to waiting.
void own_enemy_tick() {
    static uint64_t last = 0;
    const uint64_t now = now_ms();
    if (now - last < kLookAgainMs) return;
    last = now;
    for (auto& [copy, w] : g_copies) {
        if (w.back || g_dead_copies.count(copy)) continue;
        const char* why = must_wait(w);
        if (!why) continue;
        w.back = true;
        w.look_again_ms = now + kLookAgainMs;
        remove_copy_paced(copy);
        if (log_turn(g_wait_logged)) {
            log::info("Enemy relay: copy 0x{:08X} \"{}\" removed for now: {}", copy, enemy_load::name(w.load()), why);
        }
    }
}
}  // namespace

void enemy_on_spawn(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < 8) return;
    if (!g_receive_enabled) {
        static bool told = false;
        if (!told) log::warn("Enemy relay: the other player's enemy copies are refused (no crash guards)");
        told = true;
        return;
    }
    const uint32_t copy = u32_at(bytes.data());
    const uint32_t n = u32_at(bytes.data() + 4);
    const auto told = g_told_identity.extract(copy);  // the EnemyTwin sent just before this, used up here
    if (g_kept_corpses.count(copy)) remove_copy_now(copy);  // its key is used again: the corpse goes
    // Only the net ids a sender hands out (H7), a load of a real size and at
    // most kKeptActions actions behind it.
    if (!is_valid_enemy_copy_key(copy) || n < 0x40 || n > kMaxLoadSize || 8 + static_cast<size_t>(n) > bytes.size() ||
        bytes.size() - 8 - n > kKeptActions * kStartActionReqSize) {
        if (log_turn(g_refused_logged)) {
            log::warn("Enemy relay: malformed enemy copy 0x{:08X} ({} bytes) ignored", copy, bytes.size());
        }
        return;
    }
    // A copy already here (or waiting) is not loaded again: a sender removes
    // it first (H8).
    const bool waiting =
        std::any_of(g_waiting.begin(), g_waiting.end(), [&](const WaitingCopy& w) { return w.copy == copy; });
    if (g_copies.count(copy) || waiting || g_copies.size() + g_waiting.size() >= kMaxCopiesHere) {
        if (log_turn(g_refused_logged)) {
            log::warn("Enemy relay: copy 0x{:08X} refused: {}", copy,
                      (waiting || g_copies.count(copy)) ? "it is already here"
                                                      : std::format("{} copies here already", kMaxCopiesHere));
        }
        return;
    }
    suppress_copy_coming(copy, std::span(bytes).subspan(8, n));
    const size_t actions = spawn_actions(bytes);  // the newest is the last
    g_waiting.push_back({copy, bytes, {}, {}, 0, spawn_now(bytes),
                         actions && aims_at_us(bytes.data() + 8 + n + (actions - 1) * kStartActionReqSize)});
    g_waiting.back().came_ms = now_ms();
    if (told) g_waiting.back().identity = told.mapped();
    load_waiting();
}

void enemy_kept_corpses_tick();

void enemy_note_game_error_key(uint32_t key) {
    if (!is_enemy_copy_key(key)) return;
    std::lock_guard lock(g_unpack_mutex);
    if (g_unpack_failed.size() < 256) g_unpack_failed.push_back(key);
}

namespace {
void actions_tick() {
    std::vector<uint32_t> failed;
    {
        std::lock_guard lock(g_unpack_mutex);
        failed.swap(g_unpack_failed);
    }
    for (uint32_t copy : failed) {
        if (!g_copies.count(copy)) continue;
        const auto v = g_copy_variant.find(copy);
        if (log_turn(g_unpack_logged)) {
            log::warn("Enemy relay: the game could not unpack copy 0x{:08X} (variant {}); removed, and this enemy is "
                      "not loaded again this session",
                      copy, v != g_copy_variant.end() ? v->second : 0);
        }
        if (!g_failed_dumped) {
            if (const auto w = g_action_watch.find(copy); w != g_action_watch.end() && !w->second.load.empty()) {
                g_failed_dumped = true;
                dump_load("could not unpack", copy, w->second.load);
            }
        }
        mark_bad_enemy(copy);
        copy_failed(copy);
        remove_copy_paced(copy);
    }
    const uint64_t now = now_ms();
    // Paused (menu) or loading: the game updates no actor, so the clocks stop.
    static uint64_t last_tick = 0;
    const uint64_t step = last_tick ? now - last_tick : 0;
    last_tick = now;
    if (puppet_local_paused() || sniffer_world_loading()) {
        for (auto& [copy, w] : g_action_watch) w.loaded_at += step, w.next_at += step;
        for (auto& [copy, at] : g_report_due) at += step;
        return;
    }
    std::vector<uint32_t> gave_up, never;
    for (auto it = g_action_watch.begin(); it != g_action_watch.end();) {
        const uint32_t copy = it->first;
        ActionWatch& w = it->second;
        if (g_dead_copies.count(copy)) {  // a corpse: its death is its last action
            it = g_action_watch.erase(it);
            continue;
        }
        CopyActionState s;
        const bool seen = horse_diag_copy_state(copy, s) && s.seen_at_ms >= w.loaded_at;
        const uint64_t age = now - w.loaded_at;
        if (seen && !s.no_action) {
            if (log_turn(g_got_action_logged)) {
                log::info("Enemy relay: copy 0x{:08X} has its action ({} ms after loading, {} re-sends)", copy, age,
                          w.resent);
            }
            if (!g_good_dumped && !w.load.empty()) {
                g_good_dumped = true;
                dump_load("worked", copy, w.load);
            }
            it = g_action_watch.erase(it);
            continue;
        }
        if (!seen) {
            if (age >= kNeverUpdatedMs) never.push_back(copy);
            ++it;
            continue;
        }
        w.seen = true;
        if (s.pending && age < kNoActionGiveUpMs) {  // an action applies in a moment
            ++it;
            continue;
        }
        if (now >= w.next_at && w.resent < kMaxResends) {
            const int n = puppet_enemy_start_actions(w.actions);
            ++w.resent;
            w.next_at = now + kResendEveryMs;
            if (log_turn(g_resend_logged)) {
                log::info("Enemy relay: copy 0x{:08X} has no action {} ms after loading; its {} actions sent again "
                          "({} of {})",
                          copy, age, n, w.resent, kMaxResends);
            }
        } else if (w.resent >= kMaxResends && age >= kNoActionGiveUpMs) {
            gave_up.push_back(copy);
        }
        ++it;
    }
    for (uint32_t copy : gave_up) {
        if (log_turn(g_gave_up_logged)) {
            log::warn("Enemy relay: copy 0x{:08X} still has no action after {} re-sends; removed, and this enemy is "
                      "not loaded again this session",
                      copy, kMaxResends);
        }
        mark_bad_enemy(copy);
        copy_failed(copy);
        remove_copy_paced(copy);
    }
    for (uint32_t copy : never) {
        if (log_turn(g_gave_up_logged)) {
            log::warn("Enemy relay: copy 0x{:08X} was never updated by the game {} s after loading (not made); removed",
                      copy, kNeverUpdatedMs / 1000);
        }
        copy_failed(copy);
        remove_copy_paced(copy);
    }
}
}  // namespace

namespace {
// A townsperson's copy that has its action and stands where the host has that one: now ours may go, no sooner.
void show_tick() {
    constexpr float kStandsM = 5.0f;
    for (auto it = g_unshown.begin(); it != g_unshown.end();) {
        const auto here = g_copies.find(*it);
        const auto at = here == g_copies.end() || g_action_watch.count(*it) ? std::nullopt : game::actor_world_position(*it);
        if (!at || !here->second.pos || distance(*at, *here->second.pos) > kStandsM) {
            ++it;
            continue;
        }
        suppress_copy_shown(here->first, here->second.load());
        it = g_unshown.erase(it);
    }
}
}  // namespace

void enemy_tick() {
    actions_tick();
    show_tick();
    own_enemy_tick();
    load_waiting();
    enemy_kept_corpses_tick();
    remove_paced_tick();
    const uint64_t t = now_ms();
    std::vector<uint32_t> wrong, lost;
    for (auto it = g_report_due.begin(); it != g_report_due.end();) {
        if (t < it->second) {
            ++it;
            continue;
        }
        const uint32_t copy = it->first;
        const auto at = report(copy);
        const auto place = g_copy_place.find(copy);
        if (!at || place == g_copy_place.end() || g_dead_copies.count(copy)) {
            g_report_tries.erase(copy);
            it = g_report_due.erase(it);
            continue;
        }
        const auto here = g_copies.find(copy);
        if (const auto clips = game::actor_clip_count(copy);
            clips && here != g_copies.end() && spawn_actions(here->second.spawn)) {
            const Bytes& spawn = here->second.spawn;  // its newest action closes it
            log::info("Enemy relay: clips: the host's copy 0x{:08X} holds {}, loaded with action 0x{:08X}{}", copy,
                      *clips, u32_at(spawn.data() + spawn.size() - kStartActionReqSize + 8), here->second.schedule_note);
            // shortcut: looked at once; a slot that ties later (its stage still loading) is missed until a reload.
            // A copy loaded again without them says so too: the host then stops sending it what it cannot play.
            if (g_copy_poses && enemy_load::identity_kind(here->second.identity) == enemy_load::OriginKind::Schedule) {
                std::lock_guard lock(g_mutex);
                g_outgoing.emplace_back(proto::RelKind::CopyPose,
                                        enemy_twin::encode_pose({copy, here->second.scheduled && *clips > 0}));
            }
        }
        const proto::Vec3 put = here != g_copies.end() && here->second.pos ? *here->second.pos : place->second;
        const auto verdict = copy_place::judge(*at, put, kBadJumpM);
        if (verdict == copy_place::Verdict::NotPlacedYet) {
            const int tries = ++g_report_tries[copy];
            const float d = distance(*at, put);
            if (tries < kNotPlacedTries) {
                if (log_turn(g_not_placed_logged)) {
                    log::info("Enemy relay: copy 0x{:08X} not placed yet ({:.0f} m short, on the way from the map "
                              "origin); looking again in {} s",
                              copy, d, kReportAgainMs / 1000);
                }
                it->second = t + kReportAgainMs;
                ++it;
                continue;
            }
            log::warn("Enemy relay: copy 0x{:08X} still not placed after {} looks ({:.0f} m short, on the way from "
                      "the map origin); removed",
                      copy, tries, d);
            lost.push_back(copy);
        } else if (verdict == copy_place::Verdict::Elsewhere) {
            wrong.push_back(copy);
        } else if (!suppress_is_person_copy(copy)) {
            suppress_copy_placed(true);
        }
        g_report_tries.erase(copy);
        it = g_report_due.erase(it);
    }
    // Every copy of 1.0.0.4090 that was looked at on the second evening (3) stayed at the map origin, and ours was
    // hidden for it: nobody to see, on the spot where the other player fought.
    for (uint32_t copy : lost) {
        copy_failed(copy);
        remove_copy_paced(copy);
    }
    for (uint32_t copy : wrong) {
        copy_failed(copy);
        const auto v = g_copy_variant.find(copy);
        const proto::Vec3 place = g_copy_place[copy];
        if (v != g_copy_variant.end() && v->second && g_bad_enemies.size() < kMaxBadEnemies) {
            g_bad_enemies.push_back({v->second, place});
        }
        log::warn("Enemy relay: copy 0x{:08X} went wrong (somewhere else, not where it was put at {:.1f}, {:.1f}, "
                  "{:.1f}); removed, and this enemy is not loaded again this session",
                  copy, place.x, place.y, place.z);
        remove_copy_paced(copy);
    }
}

void enemy_on_state(const std::vector<uint8_t>& bytes, uint64_t delay_ms) {
    if (bytes.size() < 6) return;
    uint16_t op = 0;
    std::memcpy(&op, bytes.data(), 2);
    if (op != kOpVaryHPAck && op != kOpNotifyHandleDeadAck) return;
    Bytes payload(bytes.begin() + 2, bytes.end());
    if (!valid_size(op, payload.size())) return;
    const uint32_t copy = u32_at(payload.data());
    const auto here = g_copies.find(copy);
    if (here == g_copies.end()) {
        // Still waiting for its turn: applied once it is loaded.
        bool waiting = false;
        for (WaitingCopy& w : g_waiting) {
            if (w.copy != copy) continue;
            (op == kOpVaryHPAck ? w.hp : w.dead) = bytes;
            w.state_delay_ms = delay_ms;
            waiting = true;
        }
        // One that failed: its camp stays hidden all the same.
        if (!waiting && op == kOpNotifyHandleDeadAck) suppress_copy_died(copy);
        return;
    }
    if (op == kOpVaryHPAck) here->second.hp = bytes;  // it may have to wait again
    // +4 stat | +8 u64 HP x1000. Each drop, capped: a session's log shows their numbers arrive (not the bar).
    if (op == kOpVaryHPAck && u32_at(payload.data() + 4) == 0x000F4240) {
        static std::map<uint32_t, uint64_t> s_hp;
        static uint32_t s_log = 0;
        uint64_t hp;
        std::memcpy(&hp, payload.data() + 8, 8);
        uint64_t& last = s_hp[copy];
        if ((!last || hp < last) && s_log++ < 200) {
            log::info("Enemy relay: received from the other player's game: copy 0x{:08X} at {} hp", copy, hp / 1000);
        }
        last = hp;
    }
    if (!untranslate(payload)) return;
    scrub_message(op, payload, copy, capture_own_player_key());
    const uint64_t after = op == kOpNotifyHandleDeadAck ? kDeathAfterHitMs : 0;
    // One that stays for a talk goes on first: played later, what was left out would move its corpse.
    if (after && g_stay.copy == copy) stay_end();
    puppet_inject_s2c(op, payload, delay_ms + after);  // in step with its actions
    if (op == kOpNotifyHandleDeadAck) {
        g_copy_death.insert_or_assign(copy, Died{steady_now_ms(), steady_now_ms() + delay_ms + after});
        here->second.back = false;   // it would wait and load again alive
        g_dead_copies.insert(copy);  // a corpse's place reads (0, 0, 0): not a wrong copy
        // Ours is gone with it all the same, though the copy never stood.
        if (g_unshown.erase(copy)) suppress_copy_shown(copy, here->second.load());
        suppress_copy_died(copy);
        // Its loot is the other player's, unless we helped kill it: then our
        // server's twin of it gives us ours (loot_twin.h).
        const auto v = g_copy_variant.find(copy);
        // A townsperson's death never kills one of ours, nor makes a twin of it.
        const bool twin = !suppress_is_person_copy(copy) &&
                          loot_on_copy_died(copy, v != g_copy_variant.end() ? v->second : 0, delay_ms);
        if (const uint32_t own = capture_own_player_key(); own && !twin) {
            Bytes empty(5);
            empty[0] = 4;
            std::memcpy(empty.data() + 1, &copy, 4);
            Bytes gone(8);
            std::memcpy(gone.data(), &copy, 4);
            std::memcpy(gone.data() + 4, &own, 4);
            puppet_inject_s2c(kOpLootDropCharacterRewardListAck, empty, delay_ms + kNoLootAfterMs);
            puppet_inject_s2c(kOpRemoveLootableAck, gone, delay_ms + kNoLootAfterMs);
        }
        if (log_turn(g_died_logged)) {
            const auto place = [](const std::optional<proto::Vec3>& at) {
                return at ? std::format("({:.1f}, {:.1f})", at->x, at->z) : std::string("?");
            };
            const auto rot = game::actor_world_rotation(copy);
            log::info("Enemy relay: enemy copy 0x{:08X} died ({}); it faces yaw {} at {}, we stand at {}", copy,
                      twin ? "loot from its twin" : "no loot here",
                      rot ? std::format("{:.2f}", hit_batch::yaw_of(*rot)) : std::string("?"),
                      place(game::actor_world_position(copy)), place(my_position()));
        }
    }
}

void enemy_on_twin(const std::vector<uint8_t>& bytes) {
    const auto m = enemy_twin::decode(bytes);
    if (!m || !is_valid_enemy_copy_key(m->copy)) {
        if (log_turn(g_refused_logged)) log::warn("Enemy relay: malformed twin message ({} bytes) ignored", bytes.size());
        return;
    }
    g_told_identity[m->copy] = m->identity;  // a valid copy key: bounded
    suppress_copy_told(m->copy, m->identity, m->townsperson);
}

void enemy_set_copy_poses(bool on) { g_copy_poses = on; }

void enemy_on_pose(const std::vector<uint8_t>& bytes) {
    const auto m = enemy_twin::decode_pose(bytes);
    if (!m || !is_valid_enemy_copy_key(m->copy)) {
        if (log_turn(g_refused_logged)) log::warn("Enemy relay: malformed pose message ({} bytes) ignored", bytes.size());
        return;
    }
    std::lock_guard lock(g_mutex);
    const auto sent = std::find_if(g_sent.begin(), g_sent.end(), [&](const auto& s) { return s.second == m->copy; });
    if (sent == g_sent.end()) return;
    const bool changed = m->holds ? g_posing.insert(m->copy).second : g_posing.erase(m->copy) > 0;
    if (!changed) return;
    // What it is doing now, not only from its next change on: its newest upper-body action, if a sit or work one.
    const uint32_t key = sent->first;
    uint32_t pose = 0;
    if (const auto a = g_actions.find(key); a != g_actions.end()) {
        for (auto req = a->second.rbegin(); req != a->second.rend(); ++req) {
            if (req->size() != kStartActionReqSize || !u32_at(req->data() + 8)) continue;  // lower body only
            const uint32_t upper = u32_at(req->data() + 8);
            const auto learnt = g_pose_of.find(key);  // a learnt pose is calmed like a schedule-only one
            const bool pose_action = is_schedule_only(upper) || (learnt != g_pose_of.end() && learnt->second == upper);
            if (!pose_action || on_mount_locked(req->data())) break;
            Bytes one = *req;
            translate(one, key, m->copy);
            const uint32_t before = m->holds ? kActionWaitDefault : upper;  // what the copy does until now
            const uint32_t after = m->holds ? upper : kActionWaitDefault;
            std::memcpy(one.data() + 4, &before, 4);
            std::memcpy(one.data() + 8, &after, 4);
            if (!map_message_locked(kOpStartActionReq, one, m->copy)) break;
            proto::Vec3 at;
            proto::Quat turn;
            if (game::actor_world_transform(key, at, turn) && !move_parent::near_origin(&at.x)) {
                const float here[7] = {at.x, at.y, at.z, turn.x, turn.y, turn.z, turn.w};
                enemy_copy::show(one, kActionMoveData, here, here + 3);
            }
            Bytes ev(2);
            std::memcpy(ev.data(), &kOpStartActionReq, 2);
            ev.insert(ev.end(), one.begin(), one.end());
            if (g_out_events.size() < 512) g_out_events.push_back({proto::EventKind::EnemyAct, std::move(ev)});
            pose = after;
            break;
        }
    }
    static uint64_t logged = 0;
    if (log_turn(logged)) {
        log::info("Enemy relay: clips: copy 0x{:08X} of 0x{:08X} {} at the other player's (sent now: 0x{:08X})",
                  m->copy, key,
                  m->holds ? "holds them, so its sit and work actions go as they are" : "holds none any more", pose);
    }
}

void enemy_on_people(const std::vector<uint8_t>& bytes) {
    const auto list = people::decode(bytes);
    if (!list) {
        if (log_turn(g_refused_logged)) log::warn("Enemy relay: malformed people list ({} bytes) ignored", bytes.size());
        return;
    }
    if (g_receive_enabled) suppress_on_people(*list);  // without copies nobody of ours is left over
}

void enemy_reset_partner() {
    loot_reset();
    size_t sent = 0, copies = g_copies.size();
    {
        std::lock_guard lock(g_mutex);
        sent = g_sent.size();
        for (const auto& [key, copy] : g_sent) g_retired[copy - kEnemyCopyBase] = GetTickCount64();
        g_sent.clear();
        g_people_sent.clear();
        g_people_told.clear();
        g_outgoing.clear();
        g_out_events.clear();
        g_posing.clear();
        g_partner_zone = {};  // a new guest asks again
        g_dry_zone_logged.clear();
        ++g_partner_epoch;  // what a tick decided before this is not sent
        g_zone_radius = g_answered_radius = 150.0f;
        g_guest_at.reset();
    }
    g_answered_capable = false;
    g_answered_learnt = 0;
    g_sampled.clear();
    for (const auto& [copy, loaded] : g_copies) {
        puppet_remove_actor(copy);
        note_removed(copy);
        horse_diag_forget_copy(copy);
    }
    {
        std::lock_guard lock(g_copies_keys);
        g_copies.clear();
        g_stay = {};
    }
    g_unshown.clear();
    suppress_copies_reset();
    g_action_watch.clear();
    g_kept_corpses.clear();
    g_copy_variant.clear();
    g_copy_place.clear();
    g_dead_copies.clear();  // g_bad_enemies stays: same world, same enemies
    g_copy_death.clear();
    g_waiting.clear();
    g_told_identity.clear();
    g_report_due.clear();
    g_report_tries.clear();
    g_remove_queue.clear();
    if (sent || copies) {
        log::info("Enemy relay: other side changed: {} enemies to copy again, {} copies of theirs removed", sent,
                  copies);
    }
}

void enemy_drop_copies_here() {
    const size_t n = g_copies.size() + g_waiting.size();
    std::vector<uint32_t> copies;
    for (const auto& [copy, loaded] : g_copies) copies.push_back(copy);
    size_t kept = 0;
    for (uint32_t copy : copies) {
        // A corpse with our loot still to take stays a while (as on a removal).
        if (!g_kept_corpses.count(copy) && loot_keeps_copy(copy) && g_kept_corpses.size() < kMaxKeptCorpses) {
            g_kept_corpses[copy] = now_ms();
        }
        if (g_kept_corpses.count(copy)) {
            ++kept;
            continue;
        }
        remove_copy_now(copy);
    }
    for (const WaitingCopy& w : g_waiting) {
        if (w.hid_ours_ms) suppress_copy_gone(w.copy, true);  // it never comes: ours is back
    }
    g_waiting.clear();
    if (n) {
        log::info("Enemy relay: the {} copies of the other player's enemies here removed (zone off){}", n - kept,
                  kept ? std::format("; {} corpses with our loot kept a while", kept) : std::string());
    }
}


void enemy_on_remove(const std::vector<uint8_t>& bytes) {
    for (size_t i = 0; i + 4 <= bytes.size(); i += 4) {
        const uint32_t copy = u32_at(bytes.data() + i);
        std::erase_if(g_waiting, [&](const WaitingCopy& w) {
            if (w.copy != copy) return false;
            if (static int lines = 0; !suppress_is_person_copy(copy) && lines++ < 300) {
                log::info("Enemy relay: copy 0x{:08X} removed by the other side before it loaded: it waited {} s, "
                          "for {}", copy, (now_ms() - w.came_ms) / 1000, w.held_by);
            }
            if (!w.dead.empty()) suppress_copy_died(copy, w.load());  // before gone(), which would forget it
            return true;
        });
        const auto here = g_copies.find(copy);
        if (here == g_copies.end()) suppress_copy_gone(copy, true);
        if (here == g_copies.end() || g_kept_corpses.count(copy)) continue;
        here->second.back = false;  // it does not wait again
        if (loot_keeps_copy(copy) && g_kept_corpses.size() < kMaxKeptCorpses) {
            g_kept_corpses[copy] = now_ms();
            log::info("Enemy relay: enemy copy 0x{:08X} kept a while: its loot is still ours to take", copy);
            continue;
        }
        remove_copy_now(copy);
    }
}

void enemy_kept_corpses_tick() {
    const uint64_t now = now_ms();
    std::vector<uint32_t> done;
    for (const auto& [copy, since] : g_kept_corpses) {
        if (now - since >= kLootKeepMs || !loot_keeps_copy(copy)) done.push_back(copy);
    }
    for (uint32_t copy : done) remove_copy_now(copy);
}

}  // namespace cdmp::net
