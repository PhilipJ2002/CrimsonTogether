#include "mod/game/offsets.h"
#include "mod/net/native_suppress.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/enemy_load.h"
#include "common/enemy_twin.h"
#include "common/enemy_zone.h"
#include "common/keys.h"
#include "common/people.h"
#include "mod/game/actor_lookup.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/boss_share.h"
#include "mod/net/enemy_relay.h"
#include "mod/net/local_capture.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/share_state.h"
#include "mod/net/troc_sniffer.h"

namespace cdmp::net {
namespace {

using Bytes = std::vector<uint8_t>;
using enemy_load::Verdict;

constexpr uint16_t kOpActorLoadDataAck = 2005;
constexpr uint16_t kOpRemoveActorAck = 2514;  // 04 | u32 0 | u8 reason | n x u32 key
constexpr uint16_t kOpNotifyHandleDeadAck = 2664;  // 19 B: dead | killer | reason
constexpr uint16_t kOpAttackTargetAck = 2692;      // u32 target | u32 attacker | ...
constexpr uint16_t kOpUpdateFactionRelationDataAck = 2488;
// The server's messages about a held native, given back behind its load
// (fase5 §5.5; key at +0, apariencia-estado-coop.md §3): the latest of each,
// buffs in order.
constexpr uint16_t kOpVaryHPAck = 2352;               // 92 B
constexpr uint16_t kOpApplyBuffAck = 2872;            // 77 B
constexpr uint16_t kOpUnapplyBuffAck = 2696;          // 77 B
constexpr uint16_t kOpChangeMoveSessionIDAck = 2206;  // 16 B
constexpr uint16_t kOpUpdateElementalAck = 2800;      // 118 B
constexpr size_t kMaxStatePerKey = 32;
// Client->server: a native of ours fights us.
constexpr uint16_t kOpCurrentTargetChangeReq = 3142;  // u32 actor | u32 target | ...
constexpr uint16_t kOpDoFrameEventReq = 2606;         // 04 | u32 attacker | ... | kFrameEventEntry-byte target entries
constexpr uint16_t kOpChangeBattleStateReq = 2784;    // u32 actor | u8 state
// 04 | u32 NPC | u16: the NPC is about to get its weapon (a type-7 gimmick
// whose load names it; pendiente-3g §1.5).
constexpr uint16_t kOpOnDemandEquipDockingGimmickSpawnReq = 2512;
// We talk to somebody (trade, a quest's line): the step before it and the step itself (u32 who | u32 with whom), and what
// our server says to them and about what someone has to say (people.h, kTalkAnswers).
constexpr uint16_t kOpInteractionPreemptionStepReq = 2877, kOpInteractionDoStepReq = 3134;
constexpr uint16_t kOpInteractionPreemptionStepSuccessAck = 3063, kOpInteractionPreemptionStepFailAck = 3119;
constexpr uint16_t kOpInteractionDoStepSuccessAck = 2494, kOpSetQuestDialogAck = 2959;
constexpr uint64_t kTalkMs = 60000;  // our own townsperson stays that long after the last word
constexpr size_t kTalkHead = 32;     // every key of a talk message, and who does it, stand within these
constexpr uint64_t kTalkWatchMs = 20000;  // after we used a copy, what else names the two is written down
constexpr uint32_t kTalkLines = 200;      // lines about talk a session, and of the other messages kTalkOps
constexpr size_t kTalkOps = 64;
// A scene begins: 92 B with its u64 stage id at +9, then its cast's actor keys among 11 B entries. And its end.
constexpr uint16_t kOpPrepareSequencerAck = 2379, kOpDeleteSequencerAck = 3096;
constexpr size_t kSceneHead = 92;

constexpr uint8_t kReasonFar = 25;          // the server's own "far away"
constexpr uint8_t kReasonLoadScreen = 19;   // everything goes
constexpr uint8_t kReasonWeaponGone = 45;   // an NPC's weapon gimmick, after the NPC
constexpr size_t kMaxLoad = 16 * 1024;      // NPC loads are 6.6-11 KB
constexpr size_t kMaxHeld = 512;            // ~4 MB of loads at most
constexpr size_t kMaxNatives = 1024;        // passers-by go first (enemy_twin::make_room)
constexpr size_t kMaxSmallSet = 1024;
constexpr uint64_t kFightMs = 10000;        // a native that fought us this recently stays
constexpr uint64_t kArmingMs = 10000;       // a weapon load this soon after its request
constexpr uint64_t kTwinArmingMs = 2000;    // ... with the host's copy already there: only the load on its way
constexpr uint64_t kSweepEveryMs = 1000;
constexpr uint64_t kStatsEveryMs = 10000;
constexpr uint64_t kReportAfterMs = 2000, kLoginCheckAfterMs = 5000;

uint32_t u32_at(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
uint64_t now_ms() { return GetTickCount64(); }

// No C++ objects here: SEH and destructors do not mix.
bool guarded_copy(void* dst, const void* src, size_t n) {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- state shared by the three threads, under g_lock. The game's network
// thread only ever tries for it (a few spins) and delivers when it cannot.
SRWLOCK g_lock = SRWLOCK_INIT;
struct Lock {
    Lock() { AcquireSRWLockExclusive(&g_lock); }
    ~Lock() { ReleaseSRWLockExclusive(&g_lock); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
};
struct TryLock {
    bool ok = false;
    TryLock() {
        for (int i = 0; i < 64 && !(ok = TryAcquireSRWLockExclusive(&g_lock)); ++i) YieldProcessor();
    }
    ~TryLock() {
        if (ok) ReleaseSRWLockExclusive(&g_lock);
    }
    TryLock(const TryLock&) = delete;
    TryLock& operator=(const TryLock&) = delete;
};

// A native held out of the client: its load as the server sent it, and what
// the server said about it since.
struct Held {
    uint64_t seq = 0;  // arrival order (a leader before its members)
    Bytes load;
    uint32_t parent = 0;
    bool zone = false;   // a zone enemy (its own verdict, or its camp leader's)
    std::optional<enemy_twin::Spawn> spawn;
    std::optional<enemy_twin::Spawn> person;  // a townsperson (people.h), with suppress_people=1
    bool swept = false;  // was in the client: given back where it last stood
    std::optional<proto::Vec3> pos;
    std::optional<proto::Quat> rot;
    std::deque<std::pair<uint16_t, Bytes>> state;
    uint64_t since_ms = 0;
};
std::map<uint32_t, Held> g_held;
// Loads of the natives in the client that may be swept: zone enemies by the
// predicate (except where they stand), every camp member (whatever its own
// verdict: it goes with its leader) and whoever the host may send a copy of.
// enemy_relay's g_loads is wiped at 1,500 and cannot be used to give anything back.
struct Native {
    uint64_t seq = 0;
    bool passer_by = false;  // neither of the zone nor of a camp: first to go when full
    Bytes load;
    uint32_t parent = 0;
    bool zone = false;
    std::optional<enemy_twin::Spawn> spawn;
    std::vector<uint32_t> children;
    std::optional<enemy_twin::Spawn> person;  // as Held's
};
std::map<uint32_t, Native> g_natives;
std::map<uint32_t, uint64_t> g_fought;         // native -> last time it fought us
std::map<uint32_t, uint64_t> g_arming;         // native -> when it asked for a weapon
std::map<uint32_t, uint32_t> g_weapon_of;      // weapon gimmick -> native holding it
std::map<uint32_t, uint64_t> g_weapon_ms;      // weapon gimmick -> when it came
std::map<uint32_t, std::pair<uint8_t, uint64_t>> g_battle;  // native -> its last battle state, when
std::set<uint32_t> g_dead;                     // natives that died (corpses stay, to be looted)
// Natives given back: where they first stood. Their load now has another place, too far to know them by it again.
std::map<uint32_t, enemy_twin::Spawn> g_first_spawn;
std::set<uint32_t> g_ours_back;                // natives whose copy never came: the zone does not hide them
std::set<uint32_t> g_dry_held;                 // dry run: what would be held (for camp members)
std::vector<uint32_t> g_learnt;                // the host's learnt hostile factions
std::deque<std::string> g_logs;                // lines from the game's thread, written by the co-op thread
uint64_t g_seq = 0;
SpawnBreaker g_breaker;
enemy_twin::TwinBook g_twins;      // the host's copies here and which native each stands in for
people::Book g_people;             // the same for the townsfolk
std::set<uint32_t> g_person_copies;          // copies that are townsfolk
people::List g_list;                         // the host's: whom it has no copy of
std::map<uint32_t, uint64_t> g_alone;        // townsfolk of ours the host has nobody like -> since when (co-op thread)
std::map<uint32_t, uint64_t> g_talk;  // townsfolk of ours we talk to -> until when they stay
people::Obstacle g_obstacle;  // set through a copy; forgotten only when that copy's key is another's
people::TalkHold g_hold;      // the copy we talk to
std::map<uint32_t, uint64_t> g_cast;  // natives in a scene of ours -> its stage id
uint64_t g_drop_lines = 0;
struct Counters {
    uint64_t dropped = 0, would_drop = 0, swept = 0, would_sweep = 0, deferred = 0, restored = 0, restore_failed = 0,
             server_removed = 0, lock_misses = 0;
} g_count;
std::string g_hud;

// ---- read by the game's network thread without the lock
std::atomic<SuppressMode> g_mode{SuppressMode::Off};
std::atomic<bool> g_dropping{false};  // the zone is on: drop new zone loads
std::atomic<bool> g_dry{true};        // log only (also forced through cdmp_peer)
std::atomic<size_t> g_held_count{0};
std::atomic<bool> g_any_twin{false};  // a copy is here whose native may have to be hidden
std::atomic<bool> g_any_person{false};  // the same, a townsperson's
std::atomic<float> g_center_x{0}, g_center_z{0}, g_radius{150};
// What the host relays (its answer's radius: less than ours when more enemies
// than it copies are in the zone): only those are hidden. 0 = ours.
std::atomic<float> g_host_radius{0};
float hide_radius() {
    const float host = g_host_radius.load(std::memory_order_relaxed);
    const float ours = g_radius.load(std::memory_order_relaxed);
    return host > 0 && host < ours ? host : ours;
}
std::atomic<bool> g_caution{false};
enum Broken : uint8_t { kNotBroken, kRespawns, kCopiesLost };
std::atomic<Broken> g_breaker_tripped{kNotBroken};
std::atomic<bool> g_loading_screen{false};
std::atomic<uint64_t> g_lock_misses{0};

// The server's removals, seen on the game's network thread, in a lock-free
// ring: slot = (u32 tag of its sequence + 1) << 32 | key. The co-op thread
// drains it; the network thread also checks it before giving a load back.
constexpr size_t kRemovedRing = 4096;
std::atomic<uint64_t> g_removed_slots[kRemovedRing];
std::atomic<bool> g_removed_died[kRemovedRing];  // beside the slot, written before it
std::atomic<uint64_t> g_removed_head{0};
uint64_t g_removed_tail = 0;  // co-op thread

void note_server_removed(uint32_t key, bool died = false) {
    const uint64_t s = g_removed_head.fetch_add(1, std::memory_order_relaxed);
    const uint64_t tag = static_cast<uint32_t>(s + 1);
    g_removed_died[s % kRemovedRing].store(died, std::memory_order_relaxed);
    g_removed_slots[s % kRemovedRing].store(tag << 32 | key, std::memory_order_release);
}

bool removed_lately(uint32_t key) {
    for (const auto& slot : g_removed_slots) {
        const uint64_t v = slot.load(std::memory_order_acquire);
        if ((v >> 32) && static_cast<uint32_t>(v) == key) return true;
    }
    return false;
}

// Removed by the server since the ring's head was `from` (tag = sequence + 1).
bool removed_since(uint32_t key, uint64_t from) {
    for (const auto& slot : g_removed_slots) {
        const uint64_t v = slot.load(std::memory_order_acquire);
        if ((v >> 32) > static_cast<uint32_t>(from) && static_cast<uint32_t>(v) == key) return true;
    }
    return false;
}

// ---- settings (written before co-op starts)
SuppressSettings g_set;
EnemyZoneMachine g_zone;
bool g_lab_on = false, g_lab_key_was = false;
// The breaker tripped: no hiding for the rest of the session, or (copies lost) until the next connection.
std::atomic<Broken> g_broken{kNotBroken};
CopyTrust g_trust;  // co-op thread
bool g_echo_told = false;

enemy_load::ZoneRules rules_locked() { return {g_caution.load(), g_learnt}; }

bool twins_act() { return g_mode == SuppressMode::On && !g_dry && !g_broken; }
// Hidden because a copy of the host's stands in for it. Caller holds the lock.
bool twin_hides_locked(uint32_t key, const std::optional<enemy_twin::Spawn>& spawn, uint64_t now) {
    return spawn && twins_act() && !enemy_twin::ours_stays(*spawn, story_shared()) && g_twins.hides(key, now);
}

// The townsperson of ours this load is, with suppress_people=1. One of a group never (people::alone).
std::optional<enemy_twin::Spawn> person_of(std::span<const uint8_t> load) {
    if (!g_set.people || !people::alone(load)) return std::nullopt;
    return people::spawn_of(load);
}
bool stays_locked(uint32_t key, const enemy_twin::Spawn& person, uint64_t now) {
    if (enemy_twin::ours_stays(person, story_shared())) return true;
    if (const auto t = g_talk.find(key); t != g_talk.end() && now < t->second) return true;
    return g_cast.count(key) && boss_cutscene();
}
// A townsperson of ours is hidden because its copy stands here. Caller holds the lock.
bool person_hides_locked(uint32_t key, const std::optional<enemy_twin::Spawn>& person, uint64_t now) {
    return person && twins_act() && !stays_locked(key, *person, now) && g_people.hides(key, now);
}
// Which townsperson of ours each of the host's stands in for. Caller holds the lock. `loading`, `as`: one of ours whose
// load is arriving, in neither record yet.
void match_people_locked(uint32_t loading = 0, const std::optional<enemy_twin::Spawn>& as = {}) {
    std::vector<std::pair<uint32_t, enemy_twin::Spawn>> ours;
    const auto add = [&, now = now_ms()](uint32_t k, const std::optional<enemy_twin::Spawn>& person) {
        if (person && !g_dead.count(k) && !stays_locked(k, *person, now)) ours.emplace_back(k, *person);
    };
    add(loading, as);
    for (const auto& [k, h] : g_held) {
        if (k != loading) add(k, h.person);
    }
    for (const auto& [k, n] : g_natives) {
        if (k != loading) add(k, n.person);
    }
    g_people.match(ours);
}
// A townsperson of ours that the host does not have would go here.
// shortcut: none goes. Pairing misses about half of the people (2 Jan), and one of ours that is hidden with no copy is
// one nobody can talk to; extra and doubled people instead, until the two worlds' people are told apart.
bool left_over_locked(uint32_t, const std::optional<enemy_twin::Spawn>&, uint64_t) { return false; }

void queue_log(std::string line) {
    if (g_logs.size() < 256) g_logs.push_back(std::move(line));
}

const char* origin_text(enemy_load::OriginKind k) {
    switch (k) {
        case enemy_load::OriginKind::Schedule: return "S";
        case enemy_load::OriginKind::Sequence: return "Q";
        case enemy_load::OriginKind::FactionNode: return "F";
        case enemy_load::OriginKind::None: return "-";
        case enemy_load::OriginKind::Unknown: break;
    }
    return "?";
}

// The first 40 kinds of people that neither of us is sent (name, faction, origin, reason): which rule keeps them out.
std::set<std::string> g_never_shared;
void note_never_shared(std::span<const uint8_t> load) {
    const char* why = people::why_not(load);
    if (!why) return;
    const auto head = enemy_load::read_head(load);
    const std::string kind = std::format("\"{}\" faction {} origin {}: {}", enemy_load::name(load), head->faction,
                                         origin_text(enemy_load::origin(load).kind), why);
    Lock lock;
    if (g_never_shared.size() < 40 && g_never_shared.insert(kind).second) queue_log("People: never shared: " + kind);
}

// The first 30 of ours that the host does not have and that left before they were hidden. Its origin (with the
// enemies' table class of a schedule or sequence: 1 = an ambient spawn) says which of them may go sooner.
void note_went_by(uint32_t key, uint64_t alone_ms, bool complete) {
    static uint32_t told = 0;
    Lock lock;
    const auto n = g_natives.find(key);
    if (n == g_natives.end() || told >= 30) return;
    ++told;
    const auto o = enemy_load::origin(n->second.load);
    queue_log(std::format("Suppress: 0x{:08X} \"{}\", only in your world, went by before it was hidden: {} s within "
                          "{:.0f} m of the host, origin {} class {}, list {}",
                          key, enemy_load::name(n->second.load), alone_ms / 1000, people::kNearM, origin_text(o.kind),
                          enemy_load::origin_class(o.id), complete ? "complete" : "not complete"));
}

// ---- game network thread
void on_server_removal(const uint8_t* packet, uint16_t size) {
    const size_t whole = size - 5u;
    if (whole < 10) return;
    // A loading screen's removal can name more keys than fit here: its
    // reason is read first, then as many keys as fit.
    const size_t n = whole > 4096 ? 4096 : whole;
    uint8_t pl[4096];
    if (!guarded_copy(pl, packet + 5, n) || pl[0] != 0x04) return;
    if (pl[5] == kReasonLoadScreen) g_loading_screen = true;
    for (size_t i = 6; i + 4 <= n; i += 4) note_server_removed(u32_at(pl + i));
}

// Holds `load` (one record) if it is a zone native, or a member of a camp
// whose leader is held. True = do not deliver it.
// The zone hides this enemy of ours. Caller holds the lock.
bool zone_hides_locked(const std::optional<enemy_twin::Spawn>& spawn, uint64_t now) {
    return g_set.lab || (spawn && g_twins.camp_here(*spawn, now));  // the lab has no host to send copies
}

bool decide(Bytes load, bool dry) {
    const auto head = enemy_load::read_head(load);
    if (!head) return false;
    const auto tail = enemy_load::parse_tail(load);
    const uint32_t parent = tail ? tail->parent : 0;
    TryLock lock;
    if (!lock.ok) {
        g_lock_misses.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const bool member = parent && (dry ? g_dry_held.count(parent) != 0 : g_held.count(parent) != 0);
    float d = 0;
    bool zone = false, twin = false;
    const uint64_t now = now_ms();
    const auto spawn = enemy_twin::own_spawn(load);
    const auto person = person_of(load);
    bool by_person = false;
    if (!member) {
        if (head->type != 3) return false;
        zone = enemy_load::zone_check(load, rules_locked()).verdict == Verdict::Yes;
        const auto t = enemy_load::last_transform(load);
        if (!t) return false;
        d = enemy_load::flat_distance(t->pos, {g_center_x.load(), 0, g_center_z.load()});
        if (!g_dropping || !zone || d > hide_radius() || !zone_hides_locked(spawn, now)) {
            // The host's copy of it is already here (not a member whose leader is in the client: the sweep takes
            // the whole camp).
            if (person && twins_act()) {
                match_people_locked(head->key, person);
                twin = by_person = person_hides_locked(head->key, person, now);
            }
            if (!twin) {
                if (parent || !spawn || enemy_twin::ours_stays(*spawn, story_shared()) || !twins_act()) return false;
                g_twins.match({{head->key, *spawn}});
                twin = twin_hides_locked(head->key, spawn, now);
                if (!twin) return false;
            }
        }
    } else if (const auto leader = g_held.find(parent); leader != g_held.end()) {
        zone = leader->second.zone;
    }
    if (!dry && g_held.size() >= kMaxHeld && !member) return false;
    const uint64_t identity = enemy_load::spawn_identity(load);
    const bool beside = std::any_of(g_held.begin(), g_held.end(), [&](const auto& h) {
        return h.second.spawn && h.second.spawn->identity == identity;
    });
    if (!member && !by_person && g_breaker.note(identity, now, beside)) {
        // A spawner that keeps sending what it does not see: stop (co-op thread).
        g_breaker_tripped = kRespawns;
        g_dropping = false;
        return false;
    }
    if (g_drop_lines++ < 50 || g_drop_lines % 20 == 0) {
        const auto o = enemy_load::origin(load);
        queue_log(member ? std::format("Suppress: {} 0x{:08X} \"{}\", member of held 0x{:08X}",
                                       dry ? "WOULD DROP" : "dropped", head->key, enemy_load::name(load), parent)
                         : std::format("Suppress: {} load 0x{:08X} \"{}\" faction {} variant {} origin {} {:.0f} m "
                                       "from the host{}",
                                       dry ? "WOULD DROP" : "dropped", head->key, enemy_load::name(load),
                                       head->faction, head->variant, origin_text(o.kind), d,
                                       twin ? " (the host's copy of it is here)" : ""));
    }
    if (dry) {
        if (g_dry_held.size() >= kMaxSmallSet) g_dry_held.clear();
        g_dry_held.insert(head->key);
        ++g_count.would_drop;
        return false;
    }
    Held h;
    h.seq = ++g_seq;
    h.parent = parent;
    h.zone = zone;
    h.spawn = spawn;
    h.person = person;
    h.since_ms = now;
    h.load = std::move(load);
    g_held[head->key] = std::move(h);
    g_natives.erase(head->key);
    g_held_count = g_held.size();
    ++g_count.dropped;
    return true;
}

// ---- co-op thread helpers
float distance_to_center(const proto::Vec3& p) {
    return enemy_load::flat_distance(p, {g_center_x.load(), 0, g_center_z.load()});
}

// +5E state and +CF login of an actor in the client (enemy_relay's report).
bool read_login(uint32_t key, uint16_t& state, uint8_t& login) {
    const auto a = game::find_actor(key);
    return a && game::safe_read(*a + 0x5E, &state, sizeof state) && game::safe_read(*a + 0xCF, &login, sizeof login);
}

// Every copy of the load's last position (and its rotation) becomes where the
// native stood when it was swept (the method of puppet_spawn_enemy).
void place(Bytes& load, const proto::Vec3& pos, const std::optional<proto::Quat>& rot) {
    const auto t = enemy_load::last_transform(load);
    if (!t) return;
    uint8_t old_pos[12], old_rot[16];
    std::memcpy(old_pos, load.data() + t->at, sizeof old_pos);
    std::memcpy(old_rot, load.data() + t->at + 12, sizeof old_rot);
    const float p[3] = {pos.x, pos.y, pos.z};
    for (size_t j = 0; j + 12 <= load.size(); ++j) {
        if (std::memcmp(load.data() + j, old_pos, 12) == 0) {
            std::memcpy(load.data() + j, p, 12);
            j += 11;
        }
    }
    if (!rot) return;
    const float q[4] = {rot->x, rot->y, rot->z, rot->w};
    for (size_t j = 0; j + 16 <= load.size(); ++j) {
        if (std::memcmp(load.data() + j, old_rot, 16) == 0) {
            std::memcpy(load.data() + j, q, 16);
            j += 15;
        }
    }
}

Bytes remove_payload(const std::vector<uint32_t>& keys, uint8_t reason = kReasonFar) {
    Bytes p = {0x04, 0, 0, 0, 0, reason};
    for (uint32_t k : keys) {
        p.resize(p.size() + 4);
        std::memcpy(p.data() + p.size() - 4, &k, 4);
    }
    return p;
}

// At most `burst` at once, then `per_s` a second.
struct RateLimit {
    double burst, per_s;
    double tokens = 0;
    uint64_t at = 0;
    bool take(uint64_t now, double n) {
        tokens = at ? std::min(burst, tokens + static_cast<double>(now - at) * per_s / 1000.0) : burst;
        at = now;
        if (tokens < std::min(n, burst)) return false;
        tokens -= std::min(n, burst);
        return true;
    }
};

// ---- co-op thread state
struct Group {
    uint32_t leader = 0;
    std::vector<uint32_t> keys;  // leader first, members in arrival order
};
std::deque<Group> g_restore;
RateLimit g_restore_rate{10.0, 10.0};
RateLimit g_people_restore_rate{3.0, 2.0};  // townsfolk: as slowly as copies load
struct LoginCheck {
    Group group;
    std::string name;
    uint64_t report_at = 0, check_at = 0;
    bool reported = false;
    uint64_t removed_from = 0;  // the removal ring's head when it was given back
};
std::vector<LoginCheck> g_checks;
uint64_t g_last_sweep = 0, g_last_stats = 0;
std::set<uint32_t> g_deferred_told;  // leaders whose deferral was logged this zone
std::set<uint32_t> g_would_sweep;    // dry run: leaders already logged
uint32_t g_answer_seq = 0;
bool g_answer_on = false, g_answered = false;
Counters g_count_logged;

// Groups of the held natives: each leader with every held native under it, in
// arrival order (the leader came first). A member whose leader is no longer
// held (it died, or the server removed it) is its own group: restore_tick cuts
// the tie, for the client destroys one that names a parent it does not have
// (eErrNoParentsNotExist). So is one of g_ours_back: the rest of its camp has its copies. Groups go in the order
// their leaders came. Caller holds the lock.
std::deque<Group> held_groups_locked() {
    std::map<uint32_t, std::vector<std::pair<uint64_t, uint32_t>>> by_root;
    for (const auto& [k, h] : g_held) {
        uint32_t root = k;
        for (int depth = 0; depth < 8 && !g_ours_back.count(root); ++depth) {
            const uint32_t parent = g_held.at(root).parent;
            if (!parent || !g_held.count(parent) || g_ours_back.count(parent)) break;
            root = parent;
        }
        by_root[root].emplace_back(h.seq, k);
    }
    std::vector<std::pair<uint64_t, Group>> groups;
    for (auto& [root, members] : by_root) {
        std::sort(members.begin(), members.end());
        Group g{root, {}};
        g.keys.push_back(root);
        for (const auto& m : members) {
            if (m.second != root) g.keys.push_back(m.second);
        }
        groups.emplace_back(g_held.at(root).seq, std::move(g));
    }
    std::sort(groups.begin(), groups.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::deque<Group> out;
    for (auto& [seq, g] : groups) out.push_back(std::move(g));
    return out;
}

// What nothing hides any more comes back: g_restore is every held group that is neither of the zone (within what
// the host relays, g_ours_back aside) nor has a member whose copy is here. Worked out anew each time, so nothing
// stays hidden because an event was missed: the zone kept hiding, up to 250 m away, enemies whose copy the host had
// dropped at 170 m.
void plan_give_back(uint64_t now) {
    const bool zone = g_dropping && !g_dry;
    const float host = hide_radius();
    // The host drops a copy 20 m beyond the radius; beyond a smaller one, sooner: it makes room for nearer ones.
    const float keep_m = host + (host < g_radius.load() ? 5.0f : 20.0f);
    const bool away = g_zone.grace_until() > now;  // the host respawned elsewhere and is coming back
    Lock lock;
    g_restore.clear();
    for (Group& g : held_groups_locked()) {
        const Held& leader = g_held.at(g.leader);
        bool hide = false;
        if (zone && leader.zone && !g_ours_back.count(g.leader)) {
            std::optional<proto::Vec3> at = leader.pos;
            if (!at) {
                if (const auto t = enemy_load::last_transform(leader.load)) at = t->pos;
            }
            hide = away || !at || distance_to_center(*at) <= keep_m;
        }
        for (uint32_t k : g.keys) {
            hide = hide || twin_hides_locked(k, g_held.at(k).spawn, now) || person_hides_locked(k, g_held.at(k).person, now);
        }
        // One the host does not have stays hidden while it is near the host.
        if (!hide && zone && left_over_locked(g.leader, leader.person, now)) {
            const auto at = leader.pos ? leader.pos : std::optional(leader.person->place);
            hide = away || distance_to_center(*at) <= people::kDropM;
        }
        if (!hide) g_restore.push_back(std::move(g));
    }
    // Townsfolk last: their slower turn must not hold an enemy back.
    std::stable_partition(g_restore.begin(), g_restore.end(), [](const Group& g) { return !g_held.at(g.leader).person; });
}

void forget_held(const char* why) {
    size_t n = 0;
    {
        Lock lock;
        n = g_held.size();
        for (const auto& [k, h] : g_held) g_twins.ours_gone(k), g_people.ours_gone(k);
        g_held.clear();
        g_first_spawn.clear();
        g_ours_back.clear();
        g_talk.clear();
        g_cast.clear();
        g_held_count = 0;
    }
    g_restore.clear();
    if (n) log::info("Suppress: {} held natives forgotten ({}); they come back with the next load", n, why);
}

const char* why_text(EnemyZoneMachine::Why w) {
    using W = EnemyZoneMachine::Why;
    switch (w) {
        case W::Far: return "host far away";
        case W::LinkLost: return "link lost";
        case W::HostGone: return "the host's character is gone";
        case W::HostJumped: return "the host travelled";
        case W::YouJumped: return "you travelled";
        case W::LoadingScreen: return "loading screen";
        case W::NotInWorld: return "you are not in the world";
        case W::HostStopped: return "the host stopped relaying";
        case W::Stopped: return "stopped";
        case W::None: break;
    }
    return "-";
}

// Townsfolk only with the crash guards for an empty action record and an action start: without them a copy of one
// crashed the game (31 Dec).
bool ask_people() {
    if (!g_set.people) return false;
    if (puppet_villager_guards()) return true;
    static bool told = false;  // the co-op thread's
    if (!std::exchange(told, true)) {
        log::warn("Suppress: the host's townsfolk are not asked for: a crash guard for them (empty action record, action "
                  "start) is not installed");
    }
    return false;
}

proto::EnemyZoneMsg request(bool on) {
    proto::EnemyZoneMsg m;
    m.flags = static_cast<uint8_t>((on ? proto::EnemyZoneMsg::kOn : 0) |
                                   (g_dry ? proto::EnemyZoneMsg::kDryRun : 0) |
                                   (g_caution ? proto::EnemyZoneMsg::kCaution : 0) |
                                   (ask_people() ? proto::EnemyZoneMsg::kPeople : 0));
    m.seq = g_zone.seq();
    m.radius_m = g_radius;
    return m;
}

size_t natives_in_zone() {
    Lock lock;
    size_t n = 0;
    for (const auto& [k, nat] : g_natives) {
        if (!nat.zone) continue;
        const auto t = enemy_load::last_transform(nat.load);
        if (t && distance_to_center(t->pos) <= hide_radius()) ++n;
    }
    return n;
}

// The step's consequences (zone on / off) and the message for the host.
std::optional<proto::EnemyZoneMsg> apply(const EnemyZoneMachine::Step& st) {
    std::optional<proto::EnemyZoneMsg> out;
    const bool lab = g_set.lab;
    if (st.ask && !lab) out = request(true);
    if (st.withdraw && !lab) out = request(false);
    if (st.turned_on) {
        g_deferred_told.clear();
        g_would_sweep.clear();
        {
            Lock lock;
            g_people.together(true);
        }
        g_dropping = true;
        g_last_sweep = 0;
        log::info("Suppress: zone ON ({} {:.0f} m away, {} natives to hide){}", lab ? "lab centre" : "host",
                  g_zone.last_distance(), natives_in_zone(), g_dry ? " - DRY RUN: nothing is hidden" : "");
    }
    if (st.turned_off) {
        g_dropping = false;
        g_host_radius = 0;
        {
            Lock lock;
            g_dry_held.clear();
            g_ours_back.clear();  // the next zone brings new copies
            g_people.together(false);
            g_talk.clear();
            g_list = {};
        }
        // The host's copies go here and now; the host removes its own on EnemyZone{off}.
        if (!g_dry && !lab) enemy_drop_copies_here();
        // Only a loading screen takes everything away (seen in suppress_tick too). After any other jump the server
        // removes what is far, and the rest was left invisible beside us.
        const bool all_gone = !st.restore && st.why != EnemyZoneMachine::Why::YouJumped &&
                              st.why != EnemyZoneMachine::Why::NotInWorld;
        size_t held = 0;
        plan_give_back(now_ms());
        {
            Lock lock;
            held = g_held.size();
        }
        log::info("Suppress: zone OFF ({}), {}", why_text(st.why),
                  g_dry ? std::string("dry run")
                  : all_gone ? std::format("nothing to give back ({} held forgotten)", held)
                  : !g_set.restore ? std::format("{} held stay hidden ([coop] suppress_restore=0)", held)
                                   : std::format("restoring {} in {} groups", held, g_restore.size()));
        if (!g_dry && all_gone) forget_held(why_text(st.why));
    } else if (st.paused) {
        log::info("Suppress: the host died and reappeared {:.0f} m away: zone kept {} s (your enemies stay hidden)",
                  g_zone.last_distance(), g_zone.settings().respawn_grace_ms / 1000);
    } else if (st.resumed) {
        log::info("Suppress: the host is back ({:.0f} m): the zone continues", g_zone.last_distance());
    } else if (st.why == EnemyZoneMachine::Why::HostStopped) {
        log::warn("Suppress: the host does not relay its enemies ([dev] enemy_relay=1 and automatic copies, "
                  "Ctrl+F7, on the host): nothing is hidden; asking again in 30 s");
    }
    return out;
}

// A native holding a weapon stays while it fights: its last battle state is
// not 0, or went 0 less than kFightMs ago, or (no state seen) the weapon is
// under 30 s old. The server does not take weapons back when a fight ends
// (zona-tras-muerte-anfitrion.md C3): without this they were kept for good.
bool fighting_or_fresh(uint32_t npc, uint64_t now, const std::map<uint32_t, std::pair<uint8_t, uint64_t>>& battle,
                       uint64_t weapon_ms) {
    if (auto b = battle.find(npc); b != battle.end()) {
        return b->second.first != 0 || now - b->second.second < kFightMs;
    }
    return now - weapon_ms < 30000;
}

// ---- the sweep: natives already in the client, inside the zone and at rest, or whose copy is here
void sweep(uint64_t now) {
    struct Info {
        uint32_t parent;
        bool zone, twin, back;  // back: the zone does not hide it (g_ours_back, or no copy of its camp is here yet)
        std::vector<uint32_t> children;
        bool left = false;  // a townsperson the host does not have
    };
    std::map<uint32_t, Info> natives;  // the living ones
    std::map<uint32_t, uint64_t> fought, arming;
    std::map<uint32_t, uint64_t> armed;  // native -> its newest weapon's time
    std::map<uint32_t, std::vector<uint32_t>> weapons;  // native -> its weapon gimmicks
    std::map<uint32_t, std::pair<uint8_t, uint64_t>> battle;
    std::set<uint32_t> dead;
    std::vector<uint32_t> copies;  // townsfolk copies standing here
    bool complete = false;
    {
        Lock lock;
        copies = g_people.standing();
        complete = g_list.complete;
        for (const auto& [k, n] : g_natives) {
            if (g_dead.count(k)) continue;
            natives[k] = {n.parent, n.zone,
                          twin_hides_locked(k, n.spawn, now) || person_hides_locked(k, n.person, now),
                          g_ours_back.count(k) != 0 || !zone_hides_locked(n.spawn, now), n.children};
            natives[k].left = left_over_locked(k, n.person, now);
        }
        fought = g_fought;
        arming = g_arming;
        battle = g_battle;
        for (const auto& [gimmick, npc] : g_weapon_of) {
            weapons[npc].push_back(gimmick);
            const auto w = g_weapon_ms.find(gimmick);
            armed[npc] = std::max(armed[npc], w == g_weapon_ms.end() ? uint64_t{0} : w->second);
        }
        dead = g_dead;
    }
    // Camps, leader first. The dead stay where they are, corpses to loot; a camp whose leader died goes one by one.
    std::map<uint32_t, std::vector<uint32_t>> groups;
    for (const auto& [k, n] : natives) {
        uint32_t root = k;
        for (int depth = 0; depth < 8; ++depth) {
            const auto up = natives.find(natives.at(root).parent);
            if (up == natives.end()) break;
            root = up->first;
        }
        auto& g = groups[root];
        if (g.empty()) g.push_back(root);
        if (k != root) g.push_back(k);
    }
    const float radius = hide_radius();
    std::vector<proto::Vec3> copies_at;
    for (uint32_t c : copies) {
        if (const auto at = game::actor_world_position(c)) copies_at.push_back(*at);
    }
    std::erase_if(g_alone, [&](const auto& a) {
        const auto n = natives.find(a.first);
        return n == natives.end() || !n->second.left;
    });
    for (const auto& [leader, group] : groups) {
        const Info& info = natives.at(leader);
        const bool twin = std::any_of(group.begin(), group.end(), [&](uint32_t k) { return natives.at(k).twin; });
        const bool left = !twin && info.left && group.size() == 1;
        if (!twin && !left && (!g_zone.on() || !info.zone || info.back)) continue;
        const auto pos = game::actor_world_position(leader);
        if (!pos || (!twin && distance_to_center(*pos) > (left ? people::kNearM : radius))) {
            if (const auto a = g_alone.find(leader); left && pos && a != g_alone.end()) {
                note_went_by(leader, now - a->second, complete);
                g_alone.erase(a);
            }
            continue;
        }
        if (left) {
            const uint64_t since = g_alone.try_emplace(leader, now).first->second;
            float beside = people::kBesideM + 1;
            for (const auto& c : copies_at) beside = std::min(beside, enemy_load::flat_distance(c, *pos));
            if (!complete || !people::left_over_goes(now - since, beside)) continue;
        }
        // Members the leader names that are in the client but not known here
        // (no load to give back): the whole group stays.
        const char* why = nullptr;
        for (uint32_t c : info.children) {
            if (!natives.count(c) && !dead.count(c) && game::find_actor(c)) why = "a member's load is unknown";
        }
        for (uint32_t k : group) {
            if (why) break;
            const auto a = arming.find(k);
            if (!game::find_actor(k)) why = "not all of it is loaded";
            else if (a != arming.end() && now - a->second < (twin ? kTwinArmingMs : kArmingMs)) why = "taking a weapon";
            else if ((twin || left) && enemy_held_by_us(k)) why = "in your hands";  // never out of our hands
            else if (twin) continue;  // in a fight too: the host's copy of it is there, and we would fight two
            else if (auto f = fought.find(k); f != fought.end() && now - f->second < kFightMs) why = "fighting you";
            else if (auto w = armed.find(k); w != armed.end() && fighting_or_fresh(k, now, battle, w->second)) {
                why = "holding a weapon in a fight";
            }
        }
        if (why) {
            if (g_deferred_told.size() >= kMaxSmallSet) g_deferred_told.clear();
            if (g_deferred_told.insert(leader).second) {
                ++g_count.deferred;
                log::info("Suppress: kept 0x{:08X} (group of {}): {}", leader, group.size(), why);
            }
            continue;
        }
        const float d = distance_to_center(*pos);
        std::string name;
        if (g_dry) {
            if (g_would_sweep.insert(leader).second) {
                ++g_count.would_sweep;
                {
                    Lock lock;
                    if (auto n = g_natives.find(leader); n != g_natives.end()) name = enemy_load::name(n->second.load);
                }
                log::info("Suppress: WOULD SWEEP group 0x{:08X} ({} natives, \"{}\", {:.0f} m from the host)", leader,
                          group.size(), name, d);
            }
            continue;
        }
        std::vector<std::pair<uint32_t, std::pair<std::optional<proto::Vec3>, std::optional<proto::Quat>>>> where;
        for (uint32_t k : group) where.push_back({k, {game::actor_world_position(k), game::actor_world_rotation(k)}});
        {
            Lock lock;
            bool all = g_held.size() + group.size() <= kMaxHeld;
            for (uint32_t k : group) all = all && g_natives.count(k) && !g_held.count(k);
            if (!all) continue;
            for (const auto& [k, pr] : where) {
                Native& n = g_natives[k];
                if (k == leader) name = enemy_load::name(n.load);
                Held h;
                h.seq = n.seq;
                h.load = std::move(n.load);
                h.parent = n.parent;
                h.zone = info.zone;
                h.spawn = n.spawn;
                h.person = n.person;
                h.swept = true;
                h.pos = pr.first;
                h.rot = pr.second;
                h.since_ms = now;
                g_held[k] = std::move(h);
                g_natives.erase(k);
            }
            g_held_count = g_held.size();
            g_count.swept += group.size();
        }
        puppet_inject_s2c(kOpRemoveActorAck, remove_payload(group));
        // Given back a moment ago: that check would find nobody, or remove them once they are back again.
        std::erase_if(g_checks, [&](const LoginCheck& c) {
            return std::any_of(group.begin(), group.end(), [&](uint32_t k) {
                return std::find(c.group.keys.begin(), c.group.keys.end(), k) != c.group.keys.end();
            });
        });
        // Their weapons too, as the server does (reason 45 after the NPC): not
        // given back, the server hands a new one at the next request.
        std::vector<uint32_t> gimmicks;
        for (uint32_t k : group) {
            if (auto w = weapons.find(k); w != weapons.end()) gimmicks.insert(gimmicks.end(), w->second.begin(), w->second.end());
        }
        if (!gimmicks.empty()) {
            puppet_inject_s2c(kOpRemoveActorAck, remove_payload(gimmicks, kReasonWeaponGone));
            Lock lock;
            for (uint32_t gk : gimmicks) g_weapon_of.erase(gk), g_weapon_ms.erase(gk);
        }
        log::info("Suppress: removed group 0x{:08X} ({} natives{}, \"{}\", {:.0f} m from the host){}", leader,
                  group.size(), gimmicks.empty() ? std::string() : std::format(" and their {} weapons", gimmicks.size()),
                  name, d, twin ? ": the host's copy of it is here" : left ? ": only in your world" : "");
    }
}

// ---- giving back: one group per tick, at most 10 loads a second
void restore_tick(uint64_t now, bool in_world) {
    if (g_restore.empty() || !in_world) return;
    Group& g = g_restore.front();
    bool person = false;
    {
        Lock lock;
        const auto h = g_held.find(g.leader);
        person = h != g_held.end() && h->second.person;
    }
    if (!(person ? g_people_restore_rate : g_restore_rate).take(now, static_cast<double>(g.keys.size()))) return;
    std::vector<std::pair<uint16_t, Bytes>> packets;
    std::string name;
    uint64_t oldest = now;
    {
        Lock lock;
        // The server took one of them since the plan: the next plan has the rest.
        if (!std::all_of(g.keys.begin(), g.keys.end(), [](uint32_t k) { return g_held.count(k) != 0; })) {
            g_restore.pop_front();
            g_last_sweep = 0;
            return;
        }
        // Leader and members must name each other and nobody else: a leader waits for ever for a member that died,
        // the client destroys a member without its leader and never shows one its leader does not name
        // (copias-grupo-invisibles.md §2.2).
        std::map<uint32_t, std::set<uint32_t>> named;
        for (uint32_t k : g.keys) {
            if (const auto tail = enemy_load::parse_tail(g_held.at(k).load)) {
                named[k] = {tail->children.begin(), tail->children.end()};
            }
        }
        for (uint32_t k : g.keys) {
            std::set<uint32_t> cut;
            for (uint32_t c : named[k]) {
                if (std::find(g.keys.begin(), g.keys.end(), c) == g.keys.end()) cut.insert(c);
            }
            Held& h = g_held.at(k);
            if (h.parent && !named[h.parent].count(k)) cut.insert(h.parent);
            enemy_load::cut_ties(h.load, cut);
        }
        for (uint32_t k : g.keys) {
            Held& h = g_held.at(k);
            if (k == g.leader) name = enemy_load::name(h.load);
            oldest = std::min(oldest, h.since_ms);
            if (h.swept && h.pos) {
                place(h.load, *h.pos, h.rot);
                if ((h.spawn || h.person) && g_first_spawn.size() < kMaxSmallSet) g_first_spawn[k] = h.spawn ? *h.spawn : *h.person;
            }
            packets.emplace_back(kOpActorLoadDataAck, std::move(h.load));
            if (g_set.restore_state) {
                for (auto& [op, body] : h.state) packets.emplace_back(op, std::move(body));
            }
            g_held.erase(k);
        }
        g_held_count = g_held.size();
    }
    puppet_inject_s2c_batch(packets);
    g_count.restored += g.keys.size();
    log::info("Suppress: restored group 0x{:08X} ({} natives, \"{}\", held {} s; {} messages)", g.leader, g.keys.size(),
              name, (now - oldest) / 1000, packets.size());
    if (g_checks.size() < 256) {
        g_checks.push_back({g, name, now + kReportAfterMs, now + kLoginCheckAfterMs, false,
                            g_removed_head.load(std::memory_order_acquire)});
    }
    g_restore.pop_front();
}

void check_logins(uint64_t now) {
    // Paused (menu) or loading: the game takes no message and makes no actor, so the clocks stop.
    static uint64_t last_tick = now;
    const uint64_t step = now - std::exchange(last_tick, now);
    if (puppet_local_paused() || sniffer_world_loading()) {
        for (LoginCheck& c : g_checks) c.report_at += step, c.check_at += step;
        return;
    }
    for (auto it = g_checks.begin(); it != g_checks.end();) {
        LoginCheck& c = *it;
        if (!c.reported && now >= c.report_at) {
            c.reported = true;
            for (uint32_t k : c.group.keys) {
                uint16_t state = 0;
                uint8_t login = 0;
                const auto p = game::actor_world_position(k);
                if (read_login(k, state, login)) {
                    log::info("Suppress: restored 0x{:08X} exists: state +5E 0x{:X} login +CF {} at ({:.1f}, {:.1f}, "
                              "{:.1f})",
                              k, state, login, p ? p->x : NAN, p ? p->y : NAN, p ? p->z : NAN);
                } else {
                    log::info("Suppress: restored 0x{:08X} is NOT in the game's actor list", k);
                }
            }
        }
        if (now < c.check_at) {
            ++it;
            continue;
        }
        bool all = true;
        for (uint32_t k : c.group.keys) {
            uint16_t state = 0;
            uint8_t login = 0;
            all = all && read_login(k, state, login) && login == 1;
        }
        bool server = false;
        for (uint32_t k : c.group.keys) server = server || removed_since(k, c.removed_from);
        if (!all && server) {
            log::info("Suppress: group 0x{:08X} (\"{}\") was removed by the server after coming back (it comes back "
                      "by itself)",
                      c.group.leader, c.name);
        } else if (!all) {
            ++g_count.restore_failed;
            puppet_inject_s2c(kOpRemoveActorAck, remove_payload(c.group.keys));
            log::warn("Suppress: group 0x{:08X} (\"{}\") did not log in 5 s after coming back; removed again: your "
                      "enemies come back when you move away (about 250 m) or after a loading screen",
                      c.group.leader, c.name);
        }
        it = g_checks.erase(it);
    }
}

// The server removed these keys, or they died: nothing to give back for them.
void drain_server_removals() {
    const uint64_t head = g_removed_head.load(std::memory_order_acquire);
    if (head - g_removed_tail > kRemovedRing) g_removed_tail = head - kRemovedRing;
    std::vector<std::pair<uint32_t, bool>> keys;  // key, killed
    for (; g_removed_tail < head; ++g_removed_tail) {
        const uint64_t v = g_removed_slots[g_removed_tail % kRemovedRing].load(std::memory_order_acquire);
        const auto want = static_cast<uint32_t>(g_removed_tail + 1);
        const auto tag = static_cast<uint32_t>(v >> 32);
        if (tag == want) {
            keys.emplace_back(static_cast<uint32_t>(v),
                              g_removed_died[g_removed_tail % kRemovedRing].load(std::memory_order_relaxed));
        } else if (static_cast<int32_t>(tag - want) < 0) {
            break;  // not written yet: next tick
        }
    }
    if (keys.empty()) return;
    Lock lock;
    for (const auto& [k, died] : keys) {
        if (died) g_twins.ours_died(k);  // first, so that ours_gone() does not take it for a removal
        g_twins.ours_gone(k);
        g_people.ours_gone(k);
        g_first_spawn.erase(k);
        if (g_held.erase(k)) {
            if (g_count.server_removed++ < 20) {
                queue_log(std::format("Suppress: held 0x{:08X} died or was removed by the server: forgotten", k));
            }
        }
    }
    g_held_count = g_held.size();
}

// The natives, held or in the client, that a copy may be paired with. `failed`: for a copy that will not be seen;
// one that is back for another does not count again. Caller holds the lock.
std::vector<std::pair<uint32_t, enemy_twin::Spawn>> ours_locked(bool failed) {
    std::vector<std::pair<uint32_t, enemy_twin::Spawn>> ours;
    const auto add = [&, shared = story_shared()](const auto& all) {
        for (const auto& [k, n] : all) {
            if (!n.spawn || g_dead.count(k) || enemy_twin::ours_stays(*n.spawn, shared)) continue;
            if (!failed || !g_ours_back.count(k)) ours.emplace_back(k, *n.spawn);
        }
    };
    add(g_held);
    add(g_natives);
    return ours;
}

// Which native each copy stands in for. Caller holds the lock.
void match_twins_locked(bool failed = false) { g_twins.match(ours_locked(failed)); }

void pair_twins(uint64_t now) {
    Lock lock;
    for (uint32_t k : g_twins.expire(now)) {
        const auto h = g_held.find(k);
        if (h == g_held.end()) continue;
        queue_log(std::format("Suppress: 0x{:08X} \"{}\" is still alive {} s after the host's copy of it died: {}", k,
                              enemy_load::name(h->second.load), enemy_twin::TwinBook::kAliveAfterMs / 1000,
                              h->second.zone && g_dropping ? "hidden until the zone ends"
                                                           : "it comes back, once its camp has no copy left"));
    }
    g_any_twin = twins_act() && g_twins.any();
    if (g_any_twin) match_twins_locked();
    g_people.expire(now);
    g_any_person = twins_act() && g_people.any();
    if (g_any_person) match_people_locked();
    // The host's copy came after all: the zone hides ours again, or it would reappear after that copy's death.
    std::erase_if(g_ours_back, [&](uint32_t k) { return g_twins.hides(k, now); });
    if (!g_twins.any_failed()) return;
    // Ours that loaded after its copy failed, and ours again after a zone went off.
    for (uint32_t k : g_twins.stay(ours_locked(true))) {
        if (!g_ours_back.insert(k).second) continue;
        g_last_sweep = 0;
        static uint32_t told = 0;
        if (told++ < 50) {
            queue_log(std::format("Suppress: our own 0x{:08X} stays: the host's copy of it could not be shown", k));
        }
    }
}

void log_stats(uint64_t now) {
    if (now - g_last_stats < kStatsEveryMs) return;
    g_last_stats = now;
    Counters c;
    size_t held = 0, standing = 0, someone = 0;
    {
        Lock lock;
        c = g_count;
        held = g_held.size();
        for (const uint32_t copy : g_people.standing()) ++standing, someone += g_people.ours_of(copy) != 0;
    }
    c.lock_misses = g_lock_misses.load();
    if (g_set.people && (g_zone.on() || standing)) {
        log::info("People: {} copies stand, {} are someone of yours", standing, someone);
    }
    const bool changed = std::memcmp(&c, &g_count_logged, sizeof c) != 0;
    if (!changed && !g_zone.on() && !held) return;
    g_count_logged = c;
    log::info("Suppress: zone {} | held {}, dropped {}, swept {}, deferred {}, restored {}, restore failed {}, server "
              "removed while held {} | dry run: would drop {}, would sweep {} | lock misses {}{}",
              g_zone.on() ? "on" : "off", held, c.dropped, c.swept, c.deferred, c.restored, c.restore_failed,
              c.server_removed, c.would_drop, c.would_sweep, c.lock_misses, g_broken ? " | breaker: off" : "");
}

void update_hud() {
    std::string text;
    const bool en = g_set.english;
    if (g_broken) {
        text = en ? "Zone: off (too many respawns; see CrimsonTogether.log)" : "Zona: apagada (demasiadas apariciones; ver CrimsonTogether.log)";
    } else if (g_dry) {
        text = !g_zone.on() ? ""
               : en         ? std::format("Zone {:.0f} m (test): your enemies stay", g_radius.load())
                            : std::format("Zona {:.0f} m (prueba): tus enemigos siguen", g_radius.load());
    } else if (g_zone.on() && g_zone.grace_until() > now_ms()) {
        const uint64_t left = (g_zone.grace_until() - now_ms() + 999) / 1000;
        text = en ? std::format("Zone paused: the host is coming back ({} s)", left)
                  : std::format("Zona en pausa: el anfitrión vuelve ({} s)", left);
    } else if (g_zone.on()) {
        if (g_set.lab) {
            text = en ? std::format("Lab: your enemies hidden ({:.0f} m)", g_radius.load())
                      : std::format("Laboratorio: tus enemigos ocultos ({:.0f} m)", g_radius.load());
        } else {
            text = en ? std::format("Host's enemies ({:.0f} m zone)", hide_radius())
                      : std::format("Enemigos del anfitrión (zona {:.0f} m)", hide_radius());
        }
    } else if (!g_restore.empty()) {
        text = en ? "Your enemies (coming back)" : "Tus enemigos (volviendo)";
    } else if (g_zone.state() != EnemyZoneMachine::State::Off) {
        text = en ? "Your enemies (host's zone near)" : "Tus enemigos (zona del anfitrión cerca)";
    }
    if (g_broken == kCopiesLost) {
        text = en ? "Zone: off (the other player's enemies did not appear)"
                  : "Zona: apagada (los enemigos del otro jugador no aparecieron)";
    }
    Lock lock;
    g_hud = std::move(text);
}

// ---- talking to a copy (people.h, rename_talk)
// Going out: our own hidden townsperson behind this copy. 0: none. Caller holds the lock.
uint32_t ours_behind_locked(uint32_t copy) {
    if (!g_person_copies.count(copy) || g_people.dead(copy)) return 0;
    const uint32_t ours = g_people.ours_of(copy);
    return g_held.count(ours) ? ours : 0;
}
// Coming in: the living copy that stands for this hidden townsperson of ours. 0: none. Caller holds the lock.
uint32_t copy_before_locked(uint32_t ours) {
    const uint32_t copy = g_held.count(ours) ? g_people.stands_for(ours) : 0;
    return copy && !g_people.dead(copy) ? copy : 0;
}

// In place, on a thread of the game's: only tries for the lock, and leaves the message as it is when in doubt.
void rename_packet(std::span<const people::TalkKey> table, uint32_t (*other_locked)(uint32_t), uint8_t* packet,
                   size_t size) {
    if (!packet || size < 5 + 4 || !g_set.people || !twins_act()) return;
    uint16_t op;
    uint8_t p[kTalkHead];
    const size_t n = std::min(size - 5, kTalkHead);
    if (!guarded_copy(&op, packet, 2) || !people::is_talk(table, op) || !guarded_copy(p, packet + 5, n)) return;
    TryLock lock;
    if (!lock.ok) {
        g_lock_misses.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const auto other = [&](uint32_t key) {
        const uint32_t to = other_locked(key);
        return op == people::kOpSetQuestDialogObstacleReq ? g_obstacle.target(key, p[4] != 0, to) : to;
    };
    if (people::rename_talk(table, op, {p, n}, capture_own_player_key(), other)) guarded_copy(packet + 5, p, n);
}

// For the log, all of the sniffer's writer thread: the copy we used last, and what has been told.
struct TalkWatch {
    uint32_t copy = 0, ours = 0;
    uint64_t until = 0;
} g_watch;
std::set<uint16_t> g_watch_ops;
std::set<uint64_t> g_talk_pairs;  // ours << 32 | copy
uint32_t g_talk_lines = 0;

// Where our server has a hidden townsperson of ours: where it was left. Caller holds the lock.
std::string from_you_locked(uint32_t ours, const std::optional<proto::Vec3>& me) {
    const auto h = g_held.find(ours);
    if (h == g_held.end() || !me) return "distance unknown";
    auto at = h->second.pos;
    if (!at) {
        if (const auto t = enemy_load::last_transform(h->second.load)) at = t->pos;
    }
    return at ? std::format("{:.0f} m from you", enemy_load::flat_distance(*at, *me)) : std::string("distance unknown");
}

// We greet, talk to or use `copy`.
void note_used(uint32_t copy, uint32_t own, uint64_t now) {
    const auto me = game::actor_world_position(own);
    Lock lock;
    if (!g_person_copies.count(copy) || g_people.dead(copy)) return;
    const uint32_t ours = ours_behind_locked(copy);
    if (ours) g_hold.press(copy, now);  // nobody answers for one we have none of
    if (g_talk_lines >= kTalkLines) return;
    ++g_talk_lines;
    g_watch = {copy, ours, now + kTalkWatchMs};
    queue_log(ours ? std::format("Talk: you use the host's copy 0x{:08X}: your server is asked about your own 0x{:08X}, {}",
                                 copy, ours, from_you_locked(ours, me))
                   : std::format("Talk: you use the host's copy 0x{:08X}: you have none of it", copy));
}

// What our server says about one of ours that a copy stands for.
void note_answer(uint16_t op, const uint8_t* payload, size_t size) {
    if (op != kOpSetQuestDialogAck && op != kOpInteractionPreemptionStepSuccessAck &&
        op != kOpInteractionDoStepSuccessAck && op != kOpInteractionPreemptionStepFailAck) {
        return;
    }
    uint8_t p[kTalkHead] = {};
    const size_t n = std::min(size, kTalkHead);
    std::memcpy(p, payload, n);
    const uint32_t own = capture_own_player_key();
    const bool refused = op == kOpInteractionPreemptionStepFailAck;
    const auto me = refused ? game::actor_world_position(own) : std::nullopt;
    uint32_t ours = 0, copy = 0;
    Lock lock;
    people::rename_talk(people::kTalkAnswers, op, {p, n}, own, [&](uint32_t key) {
        const uint32_t c = copy_before_locked(key);
        if (c) ours = key, copy = c;
        return c;
    });
    if (!copy) return;
    if (refused) g_hold.end(copy);
    if (g_talk_lines >= kTalkLines) return;
    if (op == kOpSetQuestDialogAck) {
        if (!g_talk_pairs.insert(static_cast<uint64_t>(ours) << 32 | copy).second) return;
        queue_log(std::format("Talk: dialogue of your own 0x{:08X} goes to the host's copy 0x{:08X}", ours, copy));
    } else if (refused) {
        queue_log(std::format("Talk: your server refused, error 0x{:08X}, {} (your own 0x{:08X}, copy 0x{:08X})",
                              u32_at(p + 12), from_you_locked(ours, me), ours, copy));
    } else {
        queue_log(std::format("Talk: your server accepted (opcode {}; your own 0x{:08X}, copy 0x{:08X})", op, ours, copy));
    }
    ++g_talk_lines;
}

// Every other message that names one of the two soon after we used a copy, once each: what may be left to rename. Of the
// server's only our own one's key: a copy's is in what we put in ourselves (its movement, its actions).
void watch_talk(bool s2c, uint16_t op, const uint8_t* p, size_t n, uint64_t now) {
    if (now >= g_watch.until || g_watch_ops.size() >= kTalkOps ||
        (s2c ? people::is_talk(people::kTalkAnswers, op) : people::is_talk(people::kTalkRequests, op))) {
        return;
    }
    for (size_t at = 0; at + 4 <= n; ++at) {
        const uint32_t key = u32_at(p + at);
        const bool ours = g_watch.ours && key == g_watch.ours;
        if (!ours && (s2c || key != g_watch.copy)) continue;
        if (!g_watch_ops.insert(op).second) return;
        Lock lock;
        queue_log(std::format("Talk: also names {} 0x{:08X}: {} opcode {} ({} B) at +{}",
                              ours ? "your own" : "the host's copy", key, s2c ? "S>C" : "C>S", op, n, at));
        return;
    }
}

}  // namespace

void suppress_configure(const SuppressSettings& s) {
    g_set = s;
    const float radius = s.lab ? s.lab_radius_m : s.radius_m;
    const float off = s.lab ? s.lab_radius_m + 20.0f : s.off_m;
    g_zone = EnemyZoneMachine({radius, off, static_cast<uint64_t>(s.wait_fight_s) * 1000,
                               s.lab ? 0 : static_cast<uint64_t>(s.respawn_grace_s) * 1000});
    g_radius = radius;
    g_caution = s.node_events;
    g_dry = s.mode != SuppressMode::On;
    g_mode = s.mode;
    if (s.mode == SuppressMode::Off) return;
    log::info("Suppress: {} | zone {:.0f} m on, {:.0f} m off | give back {} (with state {}) | fight wait {} s | "
              "host respawn grace {} s | node events {}{}",
              s.mode == SuppressMode::On ? "ON" : "DRY RUN (only logs what it would hide)", radius, off,
              s.restore ? "on" : "off", s.restore_state ? "on" : "off", s.wait_fight_s, s.respawn_grace_s,
              s.node_events ? "on" : "off",
              s.lab ? " | LAB: Ctrl+Home turns a zone around you on and off (no host, no relay)" : "");
}

SuppressMode suppress_mode() { return g_mode.load(); }

bool suppress_filter_s2c(const uint8_t* packet, uint16_t size) {
    const SuppressMode mode = g_mode.load(std::memory_order_relaxed);
    if (mode == SuppressMode::Off || !packet || size < 5) return false;
    uint8_t head[5 + 11];
    if (!guarded_copy(head, packet, 5)) return false;
    uint16_t op;
    std::memcpy(&op, head, 2);
    if (op == kOpRemoveActorAck) {
        on_server_removal(packet, size);
        return false;
    }
    if (op == kOpNotifyHandleDeadAck && size == 5 + 19) {  // never given back as if alive
        if (guarded_copy(head + 5, packet + 5, 4)) note_server_removed(u32_at(head + 5), true);
        return false;
    }
    if (op != kOpActorLoadDataAck || g_broken) return false;
    const bool dry = g_dry.load(std::memory_order_relaxed);
    const bool held = g_held_count.load(std::memory_order_relaxed) > 0;
    if (!g_dropping.load(std::memory_order_relaxed) && !held && !g_any_twin.load(std::memory_order_relaxed) &&
        !g_any_person.load(std::memory_order_relaxed)) {
        return false;
    }
    const size_t n = size - 5u;
    if (n < 0x40 || n > kMaxLoad || !guarded_copy(head + 5, packet + 5, 11)) return false;
    // u16 len | u8 type | u32 key | u32 owner: one NPC record of the game's world.
    uint16_t len;
    std::memcpy(&len, head + 5, 2);
    const uint8_t type = head[7];
    if (static_cast<size_t>(len) + 2 != n || u32_at(head + 12) != 0 || !keys::is_game_world_key(u32_at(head + 8))) {
        return false;
    }
    // Type 6 only as a member of a held camp (an animal never is a zone enemy).
    if (type != 3 && !(type == 6 && held)) return false;
    Bytes load(n);
    if (!guarded_copy(load.data(), packet + 5, n)) return false;
    return decide(std::move(load), dry);
}

bool suppress_allow_injection(const uint8_t* packet, size_t size) {
    if (g_mode.load(std::memory_order_relaxed) == SuppressMode::Off || size < 5 + 0x40) return true;
    uint16_t op, len;
    std::memcpy(&op, packet, 2);
    std::memcpy(&len, packet + 5, 2);
    if (op != kOpActorLoadDataAck || static_cast<size_t>(len) + 7 != size) return true;
    const uint32_t key = u32_at(packet + 8);
    if (!keys::is_game_world_key(key) || !removed_lately(key)) return true;
    return false;
}

void suppress_observe_s2c(const uint8_t* packet, size_t size) {
    if (g_mode.load(std::memory_order_relaxed) == SuppressMode::Off || size < 5 + 4) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    const uint8_t* p = packet + 5;
    const size_t n = size - 5;
    const uint64_t now = now_ms();
    watch_talk(true, op, p, n, now);
    note_answer(op, p, n);
    switch (op) {
        case kOpActorLoadDataAck: {
            const auto head = enemy_load::read_head({p, n});
            if (!head || head->owner != 0 || !keys::is_game_world_key(head->key)) return;
            if (head->type == 7) {
                // A weapon for a native that asked for one (each that comes
                // within kArmingMs: a second weapon too).
                Lock lock;
                if (g_arming.empty() || g_weapon_of.size() >= kMaxSmallSet) return;
                for (size_t i = 5; i + 4 <= n; ++i) {
                    const uint32_t k = u32_at(p + i);
                    auto a = g_arming.find(k);
                    if (a == g_arming.end() || now - a->second > kArmingMs) continue;
                    g_weapon_of[head->key] = k;
                    g_weapon_ms[head->key] = now;
                    break;
                }
                return;
            }
            if (head->type != 3 && head->type != 6) return;
            const std::span<const uint8_t> load(p, n);
            if (g_set.people) {
                static people::CivilianLog civilians;  // the sniffer's writer thread only
                if (const auto line = civilians.line(head->key, load)) log::info("{}", *line);
            }
            const auto tail = enemy_load::parse_tail(load);
            const uint32_t parent = tail ? tail->parent : 0;
            std::vector<uint32_t> learnt;
            {
                Lock lock;
                learnt = g_learnt;
            }
            const auto check =
                head->type == 3 ? enemy_load::zone_check(load, {g_caution.load(), learnt}) : enemy_load::Check{};
            Native nat{0, false, {}, parent, check.verdict == Verdict::Yes, enemy_twin::own_spawn(load),
                       tail ? tail->children : std::vector<uint32_t>{}};
            nat.passer_by = !nat.zone && !parent && nat.children.empty();
            nat.person = person_of(load);
            if (g_set.people && !nat.person) note_never_shared(load);
            if (nat.passer_by && !nat.spawn && !nat.person) return;  // a civilian, an animal: never hidden
            nat.load.assign(p, p + n);
            Lock lock;
            if (g_held.count(head->key)) return;  // dropped: the game never saw it
            if (check.verdict == Verdict::FollowParent) {
                const auto leader = g_natives.find(parent);
                nat.zone = leader != g_natives.end() && leader->second.zone;
            }
            if (const auto first = g_first_spawn.find(head->key); first != g_first_spawn.end()) {
                if (!nat.person || nat.spawn) nat.spawn = first->second;
                // Given back where it stood: it is still the one of its first place (and no quest's by that).
                if (nat.person) nat.person->identity = first->second.identity, nat.person->place = first->second.place;
            }
            g_natives.erase(head->key);
            if (!enemy_twin::make_room(g_natives, kMaxNatives, nat.passer_by)) return;
            nat.seq = ++g_seq;
            g_natives[head->key] = std::move(nat);
            return;
        }
        case kOpRemoveActorAck: {
            // The server's and ours: either way it is not in the client any more.
            if (n < 10 || p[0] != 0x04) return;
            Lock lock;
            for (size_t i = 6; i + 4 <= n; i += 4) {
                const uint32_t k = u32_at(p + i);
                g_natives.erase(k);
                g_fought.erase(k);
                g_arming.erase(k);
                g_dead.erase(k);
                g_battle.erase(k);
                g_weapon_of.erase(k);
                g_weapon_ms.erase(k);
                std::erase_if(g_weapon_of, [&](const auto& w) {
                    if (w.second != k) return false;
                    g_weapon_ms.erase(w.first);
                    return true;
                });
            }
            return;
        }
        case kOpNotifyHandleDeadAck: {
            if (n != 19) return;
            // Again here: the filter does not see it when loot_twin took the packet (it killed the one we hide).
            note_server_removed(u32_at(p), true);
            Lock lock;
            if (g_natives.count(u32_at(p)) && g_dead.size() < kMaxSmallSet) g_dead.insert(u32_at(p));
            return;
        }
        case kOpAttackTargetAck: {
            if (n < 8) return;
            const uint32_t target = u32_at(p), attacker = u32_at(p + 4), own = capture_own_player_key();
            if (!own) return;
            Lock lock;
            if (attacker == own && g_natives.count(target)) g_fought[target] = now;
            if (target == own && g_natives.count(attacker)) g_fought[attacker] = now;
            return;
        }
        case kOpPrepareSequencerAck: {
            if (!g_set.people || n < kSceneHead) return;
            uint64_t stage;
            std::memcpy(&stage, p + 9, sizeof stage);
            Lock lock;
            for (size_t i = kSceneHead; i + 4 <= n && g_cast.size() < kMaxSmallSet; ++i) {
                const uint32_t k = u32_at(p + i);
                if (g_held.count(k) || g_natives.count(k)) g_cast[k] = stage;
            }
            return;
        }
        case kOpDeleteSequencerAck: {
            if (!g_set.people || n < 12) return;
            uint64_t stage;
            std::memcpy(&stage, p + 4, sizeof stage);
            Lock lock;
            std::erase_if(g_cast, [&](const auto& c) { return c.second == stage; });
            return;
        }
        case kOpUpdateFactionRelationDataAck: {
            static uint64_t told = 0;
            if (told++ < 20 || told % 100 == 0) {
                log::info("Suppress: UpdateFactionRelationDataAck ({} B): faction relations changed in your world",
                          n);
            }
            return;
        }
        case kOpVaryHPAck:
        case kOpApplyBuffAck:
        case kOpUnapplyBuffAck:
        case kOpChangeMoveSessionIDAck:
        case kOpUpdateElementalAck: {
            Lock lock;
            auto it = g_held.find(u32_at(p));
            if (it == g_held.end()) return;
            auto& state = it->second.state;
            const bool latest_only = op != kOpApplyBuffAck && op != kOpUnapplyBuffAck;
            if (latest_only) std::erase_if(state, [&](const auto& s) { return s.first == op; });
            if (state.size() >= kMaxStatePerKey) {
                // Make room: the oldest buff goes (the latest HP and the like stay).
                auto buff = std::find_if(state.begin(), state.end(), [](const auto& s) {
                    return s.first == kOpApplyBuffAck || s.first == kOpUnapplyBuffAck;
                });
                if (buff == state.end()) return;
                state.erase(buff);
            }
            state.emplace_back(op, Bytes(p, p + n));
            return;
        }
        default: return;
    }
}

namespace {
// We talk to a townsperson of our own: it must not go meanwhile.
void talk_to(uint32_t who, uint64_t now) {
    Lock lock;
    const auto n = g_natives.find(who);
    if (!g_talk.count(who) && (n == g_natives.end() || !n->second.person)) return;
    if (g_talk.size() < kMaxSmallSet) g_talk[who] = now + kTalkMs;
}
}  // namespace

bool suppress_talk_holds(uint32_t copy) {
    AcquireSRWLockShared(&g_lock);
    const bool holds = g_hold.holds(copy, now_ms()) && g_person_copies.count(copy) && !g_people.dead(copy);
    ReleaseSRWLockShared(&g_lock);
    return holds;
}

void suppress_talk_c2s(uint8_t* packet, size_t size) {
    rename_packet(people::kTalkRequests, ours_behind_locked, packet, size);
}

void suppress_talk_s2c(uint8_t* packet, size_t size) {
    rename_packet(people::kTalkAnswers, copy_before_locked, packet, size);
}

void suppress_observe_c2s(const uint8_t* packet, size_t size) {
    if (g_mode.load(std::memory_order_relaxed) == SuppressMode::Off || size < 5 + 4) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    const uint8_t* p = packet + 5;
    const size_t n = size - 5;
    const uint32_t own = capture_own_player_key();
    const uint64_t now = now_ms();
    watch_talk(false, op, p, n, now);
    if (op == kOpCurrentTargetChangeReq && n >= 8) {
        if (!own || u32_at(p + 4) != own) return;
        Lock lock;
        if (g_natives.count(u32_at(p))) g_fought[u32_at(p)] = now;
    } else if (op == kOpChangeBattleStateReq && n == 5) {
        Lock lock;
        const uint32_t k = u32_at(p);
        if (!g_natives.count(k)) return;
        if (g_battle.size() < kMaxSmallSet || g_battle.count(k)) g_battle[k] = {p[4], now};
        if (p[4] != 0) g_fought[k] = now;
    } else if (op == kOpDoFrameEventReq && n >= 0x203 + cdmp::game::build_4090::kFrameEventEntry && p[0] == 0x04) {
        if (!own) return;
        bool at_us = false;
        for (size_t k = 1; k <= 30 && n >= k * cdmp::game::build_4090::kFrameEventEntry + 0x203; ++k) {
            const uint32_t t = u32_at(p + n - k * cdmp::game::build_4090::kFrameEventEntry);
            if (!keys::is_actor_key(t)) break;
            at_us = at_us || t == own;
        }
        if (!at_us) return;
        Lock lock;
        if (g_natives.count(u32_at(p + 1))) g_fought[u32_at(p + 1)] = now;
    } else if ((op == kOpInteractionPreemptionStepReq || op == kOpInteractionDoStepReq) && n >= 8) {
        if (g_set.people && own && u32_at(p) == own) {
            talk_to(u32_at(p + 4), now);
            if (op == kOpInteractionPreemptionStepReq) note_used(u32_at(p + 4), own, now);
        }
    } else if (op == people::kOpSetQuestDialogObstacleReq && n >= 5) {
        Lock lock;
        const uint32_t copy = u32_at(p);
        if (!p[4]) g_hold.end(copy);
        else if (ours_behind_locked(copy)) g_hold.talk(copy, now);
    } else if (op == kOpOnDemandEquipDockingGimmickSpawnReq && n >= 5 && p[0] == 0x04) {
        Lock lock;
        if (g_natives.count(u32_at(p + 1)) && g_arming.size() < kMaxSmallSet) g_arming[u32_at(p + 1)] = now;
    }
}

std::optional<proto::EnemyZoneMsg> suppress_tick(const ZoneInput& in) {
    if (g_mode.load() == SuppressMode::Off) return std::nullopt;
    const uint64_t now = now_ms();
    {
        std::deque<std::string> lines;
        {
            Lock lock;
            lines.swap(g_logs);
        }
        for (const auto& l : lines) log::info("{}", l);
    }
    drain_server_removals();
    std::optional<proto::EnemyZoneMsg> out;
    // Through cdmp_peer this PC is host and guest at once: hiding would also
    // hide what its relay copies. Only the dry run (and the lab) there.
    if (in.echo && !g_set.lab && g_mode == SuppressMode::On) {
        if (!g_dry) log::warn("Suppress: through cdmp_peer only the dry run (use [coop] suppress_lab=1 to hide)");
        g_dry = true;
        g_echo_told = true;
    } else if (!in.echo && g_echo_told && g_mode == SuppressMode::On && !g_zone.on()) {
        g_dry = false;  // a real partner now
        g_echo_told = false;
    }
    if (const Broken why = g_breaker_tripped.exchange(kNotBroken); why && !g_broken) {
        g_broken = why;
        log::warn("Suppress: BREAKER: {} and your enemies are given back",
                  why == kCopiesLost
                      ? std::format("{} of the host's enemies did not appear here and {} did: hiding is off until you "
                                    "connect again", g_trust.lost, g_trust.placed)
                      : std::string("the same enemies keep coming back (or too many loads a minute were dropped): "
                                    "hiding is off for this session"));
        if (auto msg = apply(g_zone.stop(EnemyZoneMachine::Why::Stopped, true, now))) out = msg;
    }
    if (g_set.lab) {
        const bool key = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_HOME) & 0x8000);
        if (key && !g_lab_key_was && !g_broken) {
            g_lab_on = !g_lab_on;
            log::info("Suppress lab: zone around you {} (radius {:.0f} m)", g_lab_on ? "ON" : "OFF", g_radius.load());
            if (!g_lab_on) apply(g_zone.stop(EnemyZoneMachine::Why::Stopped, true, now));
        }
        g_lab_key_was = key;
    }
    if (!g_broken) {
        EnemyZoneMachine::Input z;
        z.now_ms = now;
        z.in_world = in.in_world;
        z.me = in.me;
        z.host_dead = !g_set.lab && in.host_dead;
        z.loading_screen = g_loading_screen.exchange(false);
        // A loading screen removes everything at once (more keys than the
        // ring may keep): whatever is still held, zone on or not, is gone.
        if ((z.loading_screen || sniffer_world_loading()) && !g_dry && g_zone.state() != EnemyZoneMachine::State::On) {
            forget_held("loading screen");
        }
        if (g_set.lab) {
            z.linked = g_lab_on;
            z.host = in.me;
            z.host_confirmed = true;
        } else {
            z.linked = in.linked;
            z.host = in.host;
            z.host_confirmed = g_answered && g_answer_seq == g_zone.seq() && g_answer_on;
            z.host_refused = g_answered && g_answer_seq == g_zone.seq() && !g_answer_on;
        }
        {
            Lock lock;
            for (const auto& [k, t] : g_fought) z.last_fight_ms = std::max(z.last_fight_ms, t);
        }
        // The zone's centre, before a step may turn it on (the game's thread
        // reads it as soon as dropping starts).
        if (z.host) g_center_x = z.host->x, g_center_z = z.host->z;
        if (g_set.lab && !g_lab_on && g_zone.state() == EnemyZoneMachine::State::Off) {
            // Lab off: nothing to tick.
        } else if (auto msg = apply(g_zone.tick(z))) {
            out = msg;
        }
    } else {
        g_dropping = false;
    }
    if (now - g_last_sweep >= kSweepEveryMs) {
        g_last_sweep = now;
        // Paused (a menu) or loading: the host's people do not appear meanwhile, so nobody here gets older.
        if (puppet_local_paused() || sniffer_world_loading()) g_alone.clear();
        pair_twins(now);
        if (!g_broken && (g_zone.on() || g_any_twin || g_any_person)) sweep(now);
        plan_give_back(now);
        if (!g_set.restore && !g_restore.empty()) forget_held("[coop] suppress_restore=0");
    }
    restore_tick(now, in.in_world);
    check_logins(now);
    log_stats(now);
    update_hud();
    return out;
}

void suppress_on_answer(const proto::EnemyZoneMsg& a) {
    if (g_mode.load() == SuppressMode::Off) return;
    const bool news = !g_answered || a.seq != g_answer_seq || a.on() != g_answer_on;
    g_answered = true;
    g_answer_seq = a.seq;
    g_answer_on = a.on();
    if (!g_set.lab) {
        const float r = a.on() ? std::min(a.radius_m, g_radius.load()) : 0.0f;
        const float was = hide_radius();
        if (a.on() && std::fabs(r - was) >= 1.0f) {
            log::info("Suppress: the host relays its enemies within {:.0f} m (ours {:.0f} m)", r, g_radius.load());
        }
        g_host_radius = r;
        if (r + 1.0f < was) g_last_sweep = 0;  // those beyond it get no copy: back at once
    }
    {
        Lock lock;
        const auto before = g_learnt;
        g_learnt.assign(a.factions.begin(), a.factions.begin() +
                                                static_cast<ptrdiff_t>(std::min(a.factions.size(),
                                                                                proto::kMaxZoneFactions)));
        // Those of a faction the host has just learnt were seen here twice until they loaded again.
        if (g_learnt != before) {
            const auto judge = [](auto& all) {
                for (auto& [k, n] : all) {
                    if (!n.zone && enemy_load::zone_check(n.load, rules_locked()).verdict == Verdict::Yes) n.zone = true;
                }
                for (auto& [k, n] : all) {
                    if (const auto leader = all.find(n.parent); leader != all.end()) n.zone = leader->second.zone;
                }
            };
            judge(g_natives);
            judge(g_held);
        }
    }
    if (news) {
        log::info("Suppress: the host answers request {}: {}{} ({} learnt factions)", a.seq,
                  a.on() ? "it relays every zone enemy" : "it does NOT relay", a.dry_run() ? " (dry run)" : "",
                  a.factions.size());
    }
    if (a.caution() != g_caution.load()) {
        log::warn("Suppress: the host answered with node events {} (ours {})", a.caution() ? "on" : "off",
                  g_caution.load() ? "on" : "off");
    }
}

std::optional<proto::EnemyZoneMsg> suppress_stop(bool restore) {
    const uint64_t now = now_ms();
    if (g_mode.load() == SuppressMode::Off) return std::nullopt;
    g_answered = false;
    return apply(g_zone.stop(EnemyZoneMachine::Why::Stopped, restore, now));
}

bool suppress_zone_on() { return g_dropping.load() && !g_dry.load(); }

bool suppress_is_hidden(uint32_t key) {
    if (g_held_count.load(std::memory_order_relaxed) == 0) return false;
    AcquireSRWLockShared(&g_lock);
    const bool held = g_held.count(key) != 0;
    ReleaseSRWLockShared(&g_lock);
    return held;
}

void suppress_copy_told(uint32_t copy, uint64_t identity, bool townsperson) {
    if (g_mode.load() == SuppressMode::Off) return;
    Lock lock;
    g_people.forget(copy);
    g_person_copies.erase(copy);
    if (g_obstacle.copy == copy) g_obstacle = {};
    g_hold.end(copy);
    if (townsperson && g_set.people) g_person_copies.insert(copy);  // only the host says who is one
    g_twins.told(copy, identity);
    g_any_twin = twins_act() && g_twins.any();
}

void suppress_copy_coming(uint32_t copy, std::span<const uint8_t> load) {
    if (g_mode.load() == SuppressMode::Off || !g_set.people) return;
    const auto person = people::spawn_of(load);
    Lock lock;
    if (!g_person_copies.count(copy)) return;  // an enemy, a town guard that fights us too: the enemy rules
    if (!person) {
        g_person_copies.erase(copy);
        return;
    }
    const uint64_t identity = g_twins.identity_of(copy);  // told just before: it moves to the townsfolk's book
    g_twins.gone(copy, true);
    g_people.told(copy, identity);
    g_people.coming(copy, *person);
}

void suppress_on_people(const people::List& list) {
    if (g_mode.load() == SuppressMode::Off || !g_set.people) return;
    Lock lock;
    g_list = list;
}

bool suppress_is_person_copy(uint32_t copy) {
    if (!g_set.people) return false;
    AcquireSRWLockShared(&g_lock);
    const bool person = g_person_copies.count(copy) != 0;
    ReleaseSRWLockShared(&g_lock);
    return person;
}

void suppress_copy_shown(uint32_t copy, std::span<const uint8_t> load) {
    if (suppress_is_person_copy(copy)) {
        const auto person = people::spawn_of(load);
        if (!person) return;
        Lock lock;
        g_people.loaded(copy, *person);
        g_any_person = twins_act() && g_people.any();
        g_last_sweep = 0;
        return;
    }
    const auto spawn = enemy_twin::spawn_of(load);
    if (!spawn || g_mode.load() == SuppressMode::Off) return;
    Lock lock;
    g_twins.loaded(copy, *spawn);
    g_any_twin = twins_act() && g_twins.any();
    g_last_sweep = 0;
}

void suppress_copy_died(uint32_t copy, std::span<const uint8_t> load) {
    if (suppress_is_person_copy(copy)) {
        Lock lock;
        g_people.died(copy, now_ms());
        return;
    }
    const auto at = load.empty() ? std::nullopt : enemy_twin::spawn_of(load);
    Lock lock;
    g_twins.died(copy, now_ms(), at);
}

void suppress_copy_gone(uint32_t copy, bool for_good) {
    Lock lock;
    g_twins.gone(copy, for_good);
    g_people.gone(copy, for_good);
    if (for_good) g_person_copies.erase(copy);
    g_last_sweep = 0;
}

void suppress_copies_reset() {
    Lock lock;
    g_twins.clear();
    g_people.clear();
    g_person_copies.clear();
    g_list = {};
    g_talk.clear();
    g_ours_back.clear();
    g_any_twin = false;
    g_any_person = false;
    g_last_sweep = 0;
    g_trust = {};
    Broken lost = kCopiesLost;
    g_breaker_tripped.compare_exchange_strong(lost, kNotBroken);
    if (g_broken == kCopiesLost) g_broken = kNotBroken;
}

void suppress_copy_placed(bool placed) {
    if (!g_trust.note(placed)) g_breaker_tripped = kCopiesLost;
}

bool suppress_ours_back(uint32_t copy, std::span<const uint8_t> load) {
    if (suppress_is_person_copy(copy)) {  // ours is hidden only behind a copy that stands: unpaired, it is back
        Lock lock;
        g_people.gone(copy, false);
        g_last_sweep = 0;
        return false;
    }
    const auto spawn = enemy_twin::spawn_of(load);
    if (!spawn || g_mode.load() == SuppressMode::Off) return false;
    Lock lock;
    const uint32_t was = g_twins.back_of(copy);  // asked twice for one copy: still the same one of ours
    g_twins.loaded(copy, *spawn);  // one that never loaded has no pair yet
    match_twins_locked(true);
    const uint32_t ours = was ? was : g_twins.ours_of(copy);
    g_twins.gone(copy, false);
    g_any_twin = twins_act() && g_twins.any();
    g_twins.failed(copy, *spawn, ours);
    if (!ours) return false;
    g_ours_back.insert(ours);
    g_last_sweep = 0;
    return true;
}

bool suppress_own_stays(uint32_t copy, std::span<const uint8_t> load) {
    if (suppress_is_person_copy(copy)) {
        auto theirs = people::spawn_of(load);
        if (!theirs || !twins_act()) return false;
        const uint64_t now = now_ms();
        Lock lock;
        theirs->identity = g_people.identity_of(copy);
        const auto stays = [&](const auto& all) {
            return std::any_of(all.begin(), all.end(), [&](const auto& n) {
                const auto& ours = n.second.person;
                return ours && !g_dead.count(n.first) && stays_locked(n.first, *ours, now) &&
                       (enemy_twin::same(*theirs, *ours) || people::kin(*theirs, *ours));
            });
        };
        return stays(g_natives) || stays(g_held);
    }
    if (story_shared() || !twins_act()) return false;
    auto theirs = enemy_twin::spawn_of(load);
    if (!theirs) return false;
    Lock lock;
    theirs->identity = g_twins.identity_of(copy);  // its load came without its origin
    const auto same = [&](const auto& all) {
        return std::any_of(all.begin(), all.end(), [&](const auto& n) {
            const auto& ours = n.second.spawn;
            return ours && enemy_twin::ours_stays(*ours, false) && !g_dead.count(n.first) &&
                   !(n.second.zone && g_dropping) &&  // the zone hides it (suppress_node_events)
                   enemy_twin::same(*theirs, *ours);
        });
    };
    return theirs->identity && (same(g_natives) || same(g_held));
}

std::optional<HiddenTwin> suppress_twin_of(uint32_t copy) {
    std::optional<HiddenTwin> twin;
    AcquireSRWLockShared(&g_lock);
    if (const auto h = g_held.find(g_twins.ours_of(copy)); h != g_held.end()) {
        twin = HiddenTwin{h->first, h->second.spawn && h->second.spawn->stage};
    }
    ReleaseSRWLockShared(&g_lock);
    return twin;
}

namespace {
// Held or Native: it is one of this spawn.
template <class Ours>
bool of_spawn(const Ours& n, uint64_t identity) {
    return (n.person && n.person->identity == identity) || (n.spawn && n.spawn->identity == identity);
}
}  // namespace

bool suppress_own_loaded(uint64_t identity) {
    Lock lock;
    return std::any_of(g_natives.begin(), g_natives.end(),
                       [&](const auto& n) { return of_spawn(n.second, identity); });
}

uint32_t suppress_own_stage(uint64_t identity) {
    Lock lock;
    const auto find = [&](const auto& all) -> uint32_t {
        for (const auto& [key, n] : all) {
            if (!of_spawn(n, identity)) continue;
            if (const uint32_t stage = enemy_load::stage_number(n.load)) return stage;
        }
        return 0;
    };
    const uint32_t stage = find(g_natives);
    return stage ? stage : find(g_held);
}
size_t suppress_hidden_count() { return g_held_count.load(); }

std::string suppress_hud_text() {
    if (g_mode.load() == SuppressMode::Off) return {};
    AcquireSRWLockShared(&g_lock);
    std::string s = g_hud;
    ReleaseSRWLockShared(&g_lock);
    return s;
}

}  // namespace cdmp::net
