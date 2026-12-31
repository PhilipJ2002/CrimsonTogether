#include "mod/game/offsets.h"
#include "mod/net/loot_twin.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "common/enemy_load.h"
#include "common/keys.h"
#include "common/loot_request.h"
#include "mod/game/actor_lookup.h"
#include "mod/log.h"
#include "mod/net/enemy_relay.h"
#include "mod/net/local_capture.h"
#include "mod/net/native_suppress.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/share_state.h"
#include "mod/net/troc_sniffer.h"

namespace cdmp::net {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint16_t kOpActorLoadDataAck = 2005;
constexpr uint16_t kOpDoFrameEventReq = 2606;              // u8 4 | u32 attacker | ... | targets at the end (kFrameEventEntry B each)
constexpr uint16_t kOpSpawnCharacterCheatReq = 2241;       // loot::spawn_request
constexpr uint16_t kOpVaryStatCheatReq = 2657;             // loot::weaken_request, lower_request
constexpr uint16_t kOpAttackByCollisionReq = 2244;         // loot::projectile_request
constexpr uint16_t kOpCreateProjectileAck = 2958;
constexpr uint16_t kOpOnHitProjectileReq = 2290;           // loot::projectile_hit
constexpr uint16_t kOpVaryHPAck = 2352;
constexpr uint16_t kOpAddSubLevelExperienceAck = 2629;     // u32 player | u64 | u8 | u32 which | u64 amount | u16
constexpr uint16_t kOpKillCheatReq = 2590;                 // u32 victim | u32 option (0 = dies at once)
constexpr uint16_t kOpNotifyHandleDeadAck = 2664;          // u32 dead | u32 killer | u8 reason | ...
constexpr uint16_t kOpLootDropCharacterRewardListAck = 2345;  // u8 4 | u32 dead | n x 37 B
constexpr uint16_t kOpRemoveLootableAck = 2898;            // u32 dead | u32 player
constexpr uint16_t kOpInteractionPreemptionStepReq = 2877;  // u32 who | u32 target | ... (25 B)
constexpr uint16_t kOpInteractionDoStepReq = 3134;          // u32 who | u32 target | ... (16 B)
constexpr uint16_t kOpInteractionPreemptionStepSuccessAck = 3063;  // u32 who | the 25 B (target at +8)
constexpr uint16_t kOpInteractionPreemptionStepFailAck = 3119;     // u32 who | u32 target | ... | u32 error at +12
constexpr uint16_t kOpLootingDropFromDeadBodyReq = 2956;            // u32 dead | u8 | u8 (botin-invitado.md §1.4)
constexpr uint32_t kErrInteractionCondition = 0x2569C661;          // eErrNoInteractionTargetConditionCheckFail
constexpr uint64_t kRescueWaitMs = 3000;
constexpr uint16_t kOpInteractionDoStepSuccessAck = 2494;          // u32 player | the 16 B (target at +8)
constexpr uint16_t kOpAttackerAck = 2288;           // PostProcessAttackResult_AttackerAck: u32 attacker | u32 target
constexpr uint16_t kOpRemoveActorAck = 2514;        // 04 | u32 0 | u8 reason | n x u32 key
constexpr size_t kTargetEntry = cdmp::game::build_4090::kFrameEventEntry;
constexpr size_t kFirstEntry = loot::kAccessor + 13 + 2;  // no entry starts before the shortest accessor and tag
static_assert(kTargetEntry == loot::kEntry);

// The guest earns loot from a copy it hit lately, close to it; a few at most.
constexpr uint64_t kHitWindowMs = 30000;
constexpr size_t kMaxSpawnsPer5Min = 30;
// Our own enemies that die with the copies: only as many as our world has, but a big camp falls in one go.
constexpr size_t kMaxNativesPer5Min = 60;
// The twin's load came 5-7 s after the request in other tools; matched by
// variant and place. One that comes later still never shows and dies, with
// no loot (it was already given up).
constexpr uint64_t kTwinWaitMs = 15000;
constexpr uint64_t kKillOnSightMs = 120000;
constexpr float kTwinMatchDistance = 3.0f;
// A twin not seen dead this long after KillCheatReq: asked again, a few times.
constexpr uint64_t kKillConfirmMs = 3000;
constexpr int kKillTries = 3;
constexpr size_t kMaxTracked = 256;
// When a kill with credit has not worked, KillCheatReq: soon for the twin that gives the loot (it is waited for),
// late for our own enemy (nobody sees it: more time for a way with credit).
constexpr uint64_t kTwinCheatMs = 1300, kNativeCheatMs = 2900;
// A blow of ours can be dealt again only while its action still runs: the host's word of the death takes ~0.1-0.3 s.
constexpr uint64_t kBlowFreshMs = 1500;
constexpr size_t kMaxPlaces = 4096;

struct Pending {
    uint32_t copy = 0, variant = 0;
    float pos[3] = {};
    uint64_t asked_ms = 0;
    bool loot = true;     // false: given up, only hidden and killed if it comes
    bool credit = false;  // it dies by our hand (experience), not by KillCheatReq
    bool sent = false;    // the request went to our server
};
struct Twin {
    uint32_t copy = 0;  // 0: no loot for it (it came late)
    uint64_t kill_ms = 0;
    int tries = 0;
    bool dead = false;
    uint64_t refused_ms = 0;  // the server refused to loot it (condition check): rescue asked then
};

// An enemy of our server being killed with credit.
struct Job {
    loot::Kill kill;
    std::array<float, 3> pos{};  // where it stands on our server
    bool twin = false;           // made for its loot (g_twins); else our own enemy
    bool shooting = false;       // waiting for our server to name the projectile we asked for
    int blows = 0;               // real blows of ours given to it
    Pending loot;                // copy != 0: the twin to ask for once this one is dead
};

std::atomic<bool> g_enabled{false};
SRWLOCK g_lock = SRWLOCK_INIT;
std::map<uint32_t, uint64_t> g_hit_ms;  // copy -> our last blow on it
std::set<uint32_t> g_done;              // copies already decided
std::deque<Pending> g_pending;          // twins asked for, not seen yet
std::map<uint32_t, uint32_t> g_twin_of;  // copy -> twin
std::map<uint32_t, Twin> g_twins;        // twin -> its state
loot::Budget g_spawns{kMaxSpawnsPer5Min, 300000}, g_natives{kMaxNativesPer5Min, 300000};
loot::TwinSupply g_supply;
std::map<uint32_t, Job> g_jobs;  // victim -> its kill
std::atomic<bool> g_any_job{false};
std::set<uint32_t> g_killed;     // our own enemies that had their kill: never twice
std::map<uint32_t, std::array<float, 3>> g_places;  // where our server put its people (their loads): the hidden ones too
// Our last blow on an enemy copy, the pattern for those we build.
// shortcut: no credit before our first blow of the session, build one from nothing if that is missed.
Bytes g_blow;
uint64_t g_blow_ms = 0;
loot::Ways g_ways;
bool g_credit_seen = false, g_exp_seen = false;
std::atomic<uint64_t> g_credit_ms{0};
int g_cheats_logged = 0, g_shots_logged = 0;
std::atomic<uint64_t> g_logged{0};
std::vector<std::string> g_lines;  // under g_lock: written by loot_tick (no log I/O on the game's thread)

// Loot is the player's choice ([coop] guest_loot); while quests are shared their progress is not.
bool active() { return g_enabled || story_role() == StoryRole::Guest; }

struct Lock {
    Lock() { AcquireSRWLockExclusive(&g_lock); }
    ~Lock() { ReleaseSRWLockExclusive(&g_lock); }
};

uint64_t now_ms() { return GetTickCount64(); }
uint32_t u32_at(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

// Game packet buffers: copied and written under SEH (no C++ objects here).
bool guarded_read(void* dst, const void* src, size_t n) {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool guarded_write(void* dst, const void* src, size_t n) {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

Bytes make_packet(uint16_t op, const Bytes& payload) {
    Bytes p(5 + payload.size());
    const uint16_t len = static_cast<uint16_t>(payload.size());
    std::memcpy(p.data(), &op, 2);
    std::memcpy(p.data() + 3, &len, 2);
    std::memcpy(p.data() + 5, payload.data(), payload.size());
    return p;
}

bool send_kill(uint32_t twin) {
    Bytes b(8);
    std::memcpy(b.data(), &twin, 4);
    return sniffer_inject_c2s(make_packet(kOpKillCheatReq, b));
}

// What a server sends once a corpse is emptied: the copy offers no loot.
void no_loot_here(uint32_t copy) {
    const uint32_t own = capture_own_player_key();
    if (!own || !copy) return;
    Bytes empty(5);
    empty[0] = 4;
    std::memcpy(empty.data() + 1, &copy, 4);
    Bytes gone(8);
    std::memcpy(gone.data(), &copy, 4);
    std::memcpy(gone.data() + 4, &own, 4);
    puppet_inject_s2c(kOpLootDropCharacterRewardListAck, empty);
    puppet_inject_s2c(kOpRemoveLootableAck, gone);
}

// The load's last Transform: scale (1,1,1) then an all-FF parent; the
// position is 28 bytes before it (as enemy_relay's load_transform_ok).
bool load_position(const Bytes& load, float out[3]) {
    static const uint8_t kMarker[20] = {0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x80, 0x3F, 0x00, 0x00,
                                        0x80, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (load.size() < sizeof kMarker + 28) return false;
    for (size_t i = load.size() - sizeof kMarker; i > 28; --i) {
        if (std::memcmp(load.data() + i, kMarker, sizeof kMarker) != 0) continue;
        std::memcpy(out, load.data() + i - 28, 12);
        return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
    }
    return false;
}

float distance(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// Caller holds g_lock. The copy's twin forgotten (it keeps its own kill state).
void unalias_locked(uint32_t copy) {
    if (auto t = g_twin_of.find(copy); t != g_twin_of.end()) {
        if (auto tw = g_twins.find(t->second); tw != g_twins.end()) tw->second.copy = 0;
        g_twin_of.erase(t);
    }
}

// Caller holds g_lock. The copy's loot is here or may still come.
bool loot_coming_locked(uint32_t copy) {
    return g_twin_of.count(copy) ||
           std::any_of(g_pending.begin(), g_pending.end(), [&](const Pending& p) { return p.copy == copy && p.loot; }) ||
           std::any_of(g_jobs.begin(), g_jobs.end(), [&](const auto& j) { return j.second.loot.copy == copy; });
}

// Caller holds g_lock.
void say_locked(std::string line) {
    if (g_lines.size() < 64) g_lines.push_back(std::move(line));
}

// Caller does not hold g_lock. Our server is asked for the twin; false: it was not.
bool ask_twin(Pending p) {
    p.asked_ms = now_ms();
    {
        Lock lock;  // before the request: the twin's load can be here at once
        if (g_pending.size() >= kMaxTracked) g_pending.pop_front();
        g_pending.push_back(p);
    }
    if (sniffer_inject_c2s(make_packet(kOpSpawnCharacterCheatReq, loot::spawn_request(p.variant, p.pos)))) return true;
    Lock lock;
    std::erase_if(g_pending, [&](const Pending& q) { return q.copy == p.copy && q.loot; });
    say_locked(std::format("Loot: copy 0x{:08X} died; its twin could not be asked for", p.copy));
    return false;
}

// Co-op network thread: the next step of every kill under way.
void run_kills() {
    if (!g_any_job || sniffer_world_loading()) return;
    const uint32_t own = capture_own_player_key();
    const uint64_t now = now_ms();
    std::vector<Bytes> out;
    std::vector<uint32_t> no_loot;
    {
        Lock lock;
        const auto blow = loot::read_blow(g_blow);
        // Few at a time: the queue to our server holds 16 (a whole camp can fall at once).
        for (auto it = g_jobs.begin(); it != g_jobs.end() && out.size() < 8;) {
            const uint32_t victim = it->first;
            Job& j = it->second;
            const bool can_blow = blow && blow->action && now < g_blow_ms + kBlowFreshMs && g_ways.worth_it(loot::Way::Blow);
            const bool can_shoot = blow && own && g_ways.worth_it(loot::Way::Projectile);
            bool over = false;
            for (bool more = true; more;) {
                using Do = loot::Kill::Do;
                switch (j.kill.next(now, can_blow, can_shoot)) {
                    case Do::Weaken:
                        out.push_back(make_packet(kOpVaryStatCheatReq, loot::weaken_request(victim)));
                        break;
                    case Do::Lower:
                        out.push_back(make_packet(kOpVaryStatCheatReq, loot::lower_request(victim, j.kill.points())));
                        break;
                    case Do::Blow:
                        out.push_back(make_packet(kOpDoFrameEventReq, loot::aim_blow(g_blow, *blow, victim, j.pos.data())));
                        break;
                    case Do::Projectile: {
                        const float at[3] = {j.pos[0], j.pos[1] + 1.0f, j.pos[2]};
                        out.push_back(make_packet(kOpAttackByCollisionReq, loot::projectile_request(victim, own, at)));
                        j.shooting = true;
                        break;
                    }
                    case Do::Cheat: {
                        Bytes b(8);
                        loot::put(b, 0, victim);
                        out.push_back(make_packet(kOpKillCheatReq, b));
                        if (g_cheats_logged++ < 5) {
                            say_locked(std::format("Rewards: 0x{:08X} did not die with credit ({} tries with {}, {} with "
                                                   "{} this session); KillCheatReq: no experience from it",
                                                   victim, g_ways.tries(loot::Way::Blow), way_name(loot::Way::Blow),
                                                   g_ways.tries(loot::Way::Projectile), way_name(loot::Way::Projectile)));
                        }
                        // The twin's owner repeats it from here (loot_tick).
                        if (!j.twin) break;
                        if (auto t = g_twins.find(victim); t != g_twins.end()) t->second.kill_ms = now;
                        over = true, more = false;
                        break;
                    }
                    case Do::Over:
                        if (!j.kill.dead() && !j.twin) {
                            g_killed.erase(victim);  // still alive: its next copy's death counts
                            if (j.loot.copy) no_loot.push_back(j.loot.copy);  // it still has its loot
                            say_locked(std::format("Rewards: our own enemy 0x{:08X} could not be killed; it comes back", victim));
                        }
                        over = true, more = false;
                        break;
                    case Do::Nothing:
                        more = false;
                        break;
                }
            }
            it = over ? g_jobs.erase(it) : std::next(it);
        }
        g_any_job = !g_jobs.empty();
    }
    for (Bytes& p : out) sniffer_inject_c2s(std::move(p));  // one that does not go in is not tried again on this enemy
    for (uint32_t copy : no_loot) no_loot_here(copy);
}

// The game's posting thread, before our server sees this blow of ours (what we inject here goes in first): one of the
// enemies we are killing gets it too. The server takes each event of an action only once, so never when a target of the
// blow is on our server; the copies are not.
void share_blow(const uint8_t* payload, size_t n) {
    Bytes p(n);
    if (!guarded_read(p.data(), payload, n)) return;
    const auto blow = loot::read_blow(p);
    if (!blow || !blow->action) return;
    const uint64_t now = now_ms();
    Bytes out;
    {
        Lock lock;
        for (size_t i = 0; i < blow->count; ++i) {
            const uint32_t target = loot::blow_target(p, *blow, i);
            if (!is_valid_enemy_copy_key(target) || g_done.count(target)) return;  // a dead one: looting it
        }
        auto to = g_jobs.end();
        for (auto it = g_jobs.begin(); it != g_jobs.end(); ++it) {
            if (it->second.kill.ready(now) && (to == g_jobs.end() || it->second.blows < to->second.blows)) to = it;
        }
        if (to == g_jobs.end()) return;
        ++to->second.blows;
        to->second.kill.on_blow();
        out = loot::aim_blow(p, *blow, to->first, to->second.pos.data());
    }
    sniffer_inject_c2s(make_packet(kOpDoFrameEventReq, out));
}

// The game's network thread, every real server->client packet: what our server says about its own people and about the
// kills under way. Takes nothing out.
void watch(uint16_t op, const uint8_t* packet, size_t size) {
    switch (op) {
        case kOpActorLoadDataAck:
        case kOpRemoveActorAck:
            break;
        case kOpVaryHPAck:
        case kOpNotifyHandleDeadAck:
        case kOpCreateProjectileAck:
            if (g_any_job) break;
            return;
        case kOpAddSubLevelExperienceAck:
            if (g_credit_ms) break;
            return;
        default:
            return;
    }
    Bytes p(size - 5);
    if (!guarded_read(p.data(), packet + 5, p.size())) return;
    const uint32_t own = capture_own_player_key();
    const uint64_t now = now_ms();
    std::vector<Bytes> out;
    Pending ask;
    {
        Lock lock;
        if (op == kOpActorLoadDataAck) {
            float at[3];
            if (p.size() < 0x40 || (p[2] != 3 && p[2] != 6) || !load_position(p, at)) return;
            const uint32_t key = u32_at(p.data() + 3);
            if (!keys::is_game_world_key(key)) return;
            if (g_places.size() >= kMaxPlaces) g_places.clear();
            g_places[key] = {at[0], at[1], at[2]};
            g_killed.erase(key);  // a new one with an old key
        } else if (op == kOpRemoveActorAck) {
            for (size_t at = 6; p[0] == 4 && at + 4 <= p.size(); at += 4) g_places.erase(u32_at(p.data() + at));
        } else if (op == kOpAddSubLevelExperienceAck) {
            if (g_exp_seen || p.size() < 27 || u32_at(p.data()) != own || now > g_credit_ms + 500) return;
            g_exp_seen = true;
            say_locked(std::format("Rewards: and its experience came: +{}", loot::get<uint64_t>(p, 17)));
        } else if (op == kOpCreateProjectileAck) {
            const auto index = loot::created_projectile(p, own);
            const auto blow = loot::read_blow(g_blow);
            if (!index || !blow) return;
            for (auto& [victim, j] : g_jobs) {
                if (!j.shooting) continue;
                // Our client never had this enemy, so it cannot see the hit: we report it as it would.
                j.shooting = false;
                if (g_shots_logged++ < 5) {
                    say_locked(std::format("Rewards: our server made projectile {} for 0x{:08X}; its hit is reported",
                                           *index, victim));
                }
                const float at[3] = {j.pos[0], j.pos[1] + 1.0f, j.pos[2]};
                out.push_back(make_packet(kOpOnHitProjectileReq, loot::projectile_hit(*index, own, victim, at)));
                out.push_back(make_packet(kOpDoFrameEventReq,
                                          loot::aim_projectile(g_blow, *blow, *index, own, victim, j.pos.data())));
                break;
            }
        } else {
            const auto j = g_jobs.find(u32_at(p.data()));
            if (j == g_jobs.end()) return;
            if (int64_t hp = 0; op == kOpVaryHPAck) {
                if (loot::weakened_hp(p, hp)) j->second.kill.on_hp(hp);
                return;
            }
            if (j->second.kill.dead()) return;
            j->second.kill.on_dead();
            ask = std::exchange(j->second.loot, {});
            const loot::Way way = j->second.kill.last_way();
            const char* who = j->second.twin ? "twin" : "our own enemy";
            if (loot::died_by_us(p, own)) {
                g_ways.worked(way);
                g_credit_ms = now;
                if (!g_credit_seen || g_logged++ < 80) {
                    say_locked(std::format("Rewards: {}{} 0x{:08X} died with us as its killer, by {}",
                                           g_credit_seen ? "" : "THE FIRST KILL WITH CREDIT: ", who, j->first, way_name(way)));
                }
                g_credit_seen = true;
            } else if (p.size() >= 9 && g_logged++ < 80) {
                say_locked(std::format("Rewards: {} 0x{:08X} died without credit (killer 0x{:08X}, reason {})", who,
                                       j->first, u32_at(p.data() + 4), p[8]));
            }
        }
    }
    for (Bytes& b : out) sniffer_inject_c2s(std::move(b));
    if (ask.copy && !ask_twin(ask)) no_loot_here(ask.copy);
}

}  // namespace

void loot_set_enabled(bool on) {
    g_enabled = on;
    log::info("Co-op: loot and experience from the other player's enemies we help kill: {}",
              on ? "on (a twin on our server)" : "off");
}

void loot_observe_c2s(const uint8_t* packet, size_t size) {
    if (!active() || size < 5) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    const uint8_t* p = packet + 5;
    const size_t n = size - 5;
    // Our own requests as they really go out: one dropped on the way (the game stood in a menu, it waited 3 s) says
    // nothing about what our server accepts.
    if (op == kOpSpawnCharacterCheatReq && n == 58) {
        Lock lock;
        for (Pending& q : g_pending) {
            if (u32_at(p) == q.variant && std::memcmp(p + 0x0C, q.pos, 12) == 0) q.sent = true;
        }
        return;
    }
    if (op == kOpAttackByCollisionReq && n == 44 && u32_at(p + 36) == loot::kProjectile) {
        Lock lock;
        g_ways.tried(loot::Way::Projectile);
        return;
    }
    if (op == kOpKillCheatReq && n == 8) {
        Lock lock;
        if (auto t = g_twins.find(u32_at(p)); t != g_twins.end()) ++t->second.tries;
        return;
    }
    if (op != kOpDoFrameEventReq) return;
    if (n < kFirstEntry + kTargetEntry || p[0] != 4) return;
    const uint32_t own = capture_own_player_key();
    if (!own || u32_at(p + 1) != own) return;
    const uint64_t now = now_ms();
    Lock lock;
    for (size_t k = 1; k <= 30 && n >= k * kTargetEntry + kFirstEntry; ++k) {
        const uint32_t target = u32_at(p + n - k * kTargetEntry);
        if (!keys::is_actor_key(target)) break;
        if (!is_valid_enemy_copy_key(target)) continue;
        if (g_hit_ms.size() >= kMaxTracked) g_hit_ms.clear();
        g_hit_ms[target] = now;
    }
    // On a living copy only: our own injected ones and the looting of a corpse are no pattern.
    const std::span payload(p, n);
    const auto blow = loot::read_blow(payload);
    if (!blow) return;
    const uint32_t first = loot::blow_target(payload, *blow, 0);
    if (is_valid_enemy_copy_key(first) && !g_done.count(first)) {
        g_blow.assign(p, p + n);
        g_blow_ms = now;
    } else if (blow->action && g_jobs.count(first)) {
        g_ways.tried(loot::Way::Blow);
    }
}

bool loot_on_copy_died(uint32_t copy, uint32_t variant, uint64_t /*delay_ms*/) {
    if (!active() || !variant) return false;
    const uint64_t now = now_ms();
    const auto native = suppress_twin_of(copy);
    const auto at = game::actor_world_position(copy);
    const auto me = game::actor_world_position(capture_own_player_key());
    loot::Death d;
    d.boss = enemy_load::is_excluded_variant(variant);
    d.here = at && me;
    d.loot_on = g_enabled;
    d.shared = story_role() == StoryRole::Guest;
    d.native = native && keys::is_game_world_key(native->key);
    d.from_stage = d.native && native->from_stage;
    std::array<float, 3> pos{};
    if (d.here) {
        pos = {at->x, at->y, at->z};
        const float mine[3] = {me->x, me->y, me->z};
        d.distance = distance(pos.data(), mine);
    }
    loot::Worth w;
    bool crowded = false;
    Pending ask;  // copy 0: no twin, or not yet
    {
        Lock lock;
        if (g_done.count(copy)) return loot_coming_locked(copy);  // a repeated death message
        if (g_done.size() >= kMaxTracked) g_done.clear();
        g_done.insert(copy);
        const auto hit = g_hit_ms.find(copy);
        d.hit = hit != g_hit_ms.end() && now < hit->second + kHitWindowMs;
        d.twins_work = g_supply.works();
        const auto place = d.native ? g_places.find(native->key) : g_places.end();
        d.placed = place != g_places.end();
        w = loot::worth(d);
        if (w.native && g_killed.count(native->key)) w.native = false;
        if (w.native && !g_natives.take(now)) w.native = w.loot = false, crowded = true;  // it lives, with its loot
        if (w.loot && !g_spawns.take(now)) w.loot = false, crowded = true;
        ask.variant = variant, ask.credit = w.credit;
        std::copy(pos.begin(), pos.end(), ask.pos);
        if (w.loot) ask.copy = copy;
        if (w.native) {
            if (g_killed.size() >= kMaxTracked) g_killed.clear();
            g_killed.insert(native->key);
            // A quest's own enemy is never killed by command: that can leave the quest stuck. It comes back instead.
            Job j{loot::Kill(now, d.from_stage ? 0 : kNativeCheatMs)};
            j.pos = d.placed ? place->second : pos;
            // And it may well come back: no loot from its twin until it is dead, or it would give it twice.
            if (d.from_stage) j.loot = std::exchange(ask, {});
            g_jobs.insert_or_assign(native->key, j);
            g_any_job = true;
        }
    }
    const bool log_it = g_logged++ < 80;
    if (w.native && log_it) {
        log::info("Rewards: copy 0x{:08X} died; our own {}enemy 0x{:08X} dies with it", copy,
                  d.from_stage ? "quest's " : "", native->key);
    }
    if (!w.loot) {
        const char* why = d.boss            ? "a boss or unique enemy"
                          : !d.here         ? "it or we are not in the world"
                          : !d.loot_on      ? "guest_loot is off"
                          : !d.hit          ? "we did not hit it lately"
                          : !d.twins_work   ? "our server makes no twins"
                          : crowded         ? "too many lately"
                          : d.distance > loot::kLootDistance ? "we are too far from it"
                                                             : "our own one stays alive, with its loot";
        if (log_it) log::info("Loot: copy 0x{:08X} died; no loot for us: {}", copy, why);
        return false;
    }
    if (!ask.copy) return true;  // once our own one is dead
    if (!ask_twin(ask)) return false;
    if (log_it) {
        log::info("Loot: copy 0x{:08X} died; asking our server for its twin (variant {}) at ({:.1f}, {:.1f}, {:.1f})",
                  copy, variant, pos[0], pos[1], pos[2]);
    }
    return true;
}

void loot_tick() {
    run_kills();
    std::vector<uint32_t> no_loot, resend, refused;
    std::vector<std::string> lines;
    {
        Lock lock;
        const uint64_t now = now_ms();  // under the lock: the game's thread stamps twins too, none is from after it
        lines.swap(g_lines);
        for (auto it = g_pending.begin(); it != g_pending.end();) {
            if (it->loot && now - it->asked_ms > kTwinWaitMs) {
                // Given up: no loot, but if it still comes it is hidden and killed.
                no_loot.push_back(it->copy);
                it->loot = false;
                if (it->sent && g_supply.missed()) {
                    say_locked("Loot: our server did not make any of the last twins we asked for (this game build "
                               "refuses them?); no more loot from the other player's enemies this session");
                }
            }
            if (!it->loot && now - it->asked_ms > kKillOnSightMs) {
                it = g_pending.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = g_twins.begin(); it != g_twins.end();) {
            Twin& t = it->second;
            if (t.refused_ms && t.copy && now - t.refused_ms > kRescueWaitMs) {
                // Still not looted: no loot from it; its prompt goes (our pet stops trying).
                refused.push_back(t.copy);
                g_twin_of.erase(t.copy);
                t.copy = 0;
            }
            if (t.dead || now - t.kill_ms < kKillConfirmMs) {
                // Dead ones are kept until looted (RemoveLootableAck) or too old.
                if (t.dead && t.copy == 0 && now - t.kill_ms > kKillOnSightMs) {
                    it = g_twins.erase(it);
                    continue;
                }
                ++it;
                continue;
            }
            if (sniffer_world_loading()) {  // its KillCheatReq would only wait: no try spent
                ++it;
                continue;
            }
            if (t.tries <= kKillTries) {  // counted when they really go out
                t.kill_ms = now;
                resend.push_back(it->first);
                ++it;
                continue;
            }
            // It never died: no loot from it.
            if (t.copy) {
                no_loot.push_back(t.copy);
                g_twin_of.erase(t.copy);
            }
            say_locked(std::format("Loot: twin 0x{:08X} did not die after {} KillCheatReq; left alone", it->first, kKillTries + 1));
            it = g_twins.erase(it);
        }
    }
    for (const auto& l : lines) log::info("{}", l);
    for (uint32_t copy : no_loot) {
        log::info("Loot: no loot for copy 0x{:08X} (its twin never came or never died)", copy);
        no_loot_here(copy);
    }
    for (uint32_t copy : refused) {
        log::info("Loot: copy 0x{:08X}: its twin was refused; 3 s after asking for its drop no loot was confirmed "
                  "(result unknown: check the inventory); its prompt goes",
                  copy);
        no_loot_here(copy);
    }
    for (uint32_t twin : resend) {
        log::info("Loot: twin 0x{:08X} not dead yet; KillCheatReq again", twin);
        send_kill(twin);
    }
}

bool loot_keeps_copy(uint32_t copy) {
    if (!g_enabled) return false;
    Lock lock;
    return loot_coming_locked(copy);
}

bool loot_made_this_kill(uint32_t enemy) {
    Lock lock;
    return g_killed.count(enemy) || g_twins.count(enemy);
}

void loot_forget_copy(uint32_t copy) {
    Lock lock;
    // A twin still on its way for this copy is hidden and killed, with no loot.
    for (Pending& p : g_pending) {
        if (p.copy == copy) p.loot = false;
    }
    for (auto& [victim, j] : g_jobs) {
        if (j.loot.copy == copy) j.loot = {};
    }
    unalias_locked(copy);
    g_hit_ms.erase(copy);
    g_done.erase(copy);
}

void loot_reset() {
    std::vector<uint32_t> alive;
    {
        Lock lock;
        for (auto& [twin, t] : g_twins) {
            t.copy = 0;  // no loot to the new partner's copies
            if (t.dead) continue;
            t.kill_ms = now_ms();
            alive.push_back(twin);
        }
        g_twin_of.clear();
        for (Pending& p : g_pending) p.loot = false;
        g_hit_ms.clear();
        g_done.clear();
        // Our own enemies live on: with the next partner they can die again.
        for (const auto& [victim, j] : g_jobs) {
            if (!j.twin && !j.kill.dead()) g_killed.erase(victim);
        }
        g_jobs.clear();
        g_any_job = false;
    }
    // Now: loot_tick does not run without the other player, and nobody sees who is hitting us.
    for (uint32_t twin : alive) send_kill(twin);
}

bool loot_filter_s2c(uint8_t* packet, uint16_t size) {
    if (!packet || size < 5 + 8 || story_role() == StoryRole::Host) return false;
    uint8_t head[5 + 12] = {};
    if (!guarded_read(head, packet, size >= sizeof head ? sizeof head : 13)) return false;
    uint16_t op;
    std::memcpy(&op, head, 2);
    watch(op, packet, size);
    if (!g_enabled) return false;
    const uint8_t* p = head + 5;
    uint32_t kill = 0, copy = 0, gone_copy = 0, rescue = 0;
    bool loot = false, drop_gone = false, credit = false;
    {
        Lock lock;
        if (g_pending.empty() && g_twins.empty()) return false;
        if (op == kOpActorLoadDataAck) {
            if (g_pending.empty() || size < 5 + 0x40 || (p[2] != 3 && p[2] != 6) || u32_at(p + 7) != 0 ||
                !keys::is_game_world_key(u32_at(p + 3))) {
                return false;
            }
            // One record of a new NPC: our twin, if variant and place match a
            // pending one (a native of the same camp is never a new key here).
            uint16_t len;
            std::memcpy(&len, p, 2);
            if (static_cast<size_t>(len) + 2 != size - 5u) return false;
            Bytes load(size - 5u);
            if (!guarded_read(load.data(), packet + 5, load.size())) return false;
            const uint32_t variant = u32_at(load.data() + 0x18), key = u32_at(load.data() + 3);
            float at[3];
            if (!load_position(load, at) || g_twins.count(key) || game::find_actor(key)) return false;
            for (auto it = g_pending.begin(); it != g_pending.end(); ++it) {
                if (it->variant != variant || distance(at, it->pos) > kTwinMatchDistance) continue;
                kill = key;
                loot = it->loot;
                copy = loot ? it->copy : 0;
                credit = copy && it->credit;
                g_supply.came();
                g_twins[key] = Twin{copy, now_ms(), 0, false};
                if (copy) g_twin_of[copy] = key;
                if (credit) {
                    Job j{loot::Kill(now_ms(), kTwinCheatMs)};
                    j.pos = {at[0], at[1], at[2]};
                    j.twin = true;
                    g_jobs.insert_or_assign(key, j);
                    g_any_job = true;
                }
                g_pending.erase(it);
                break;
            }
            if (!kill) return false;
        } else if (op == kOpRemoveActorAck) {
            // The server's clean-up of a twin's corpse (~150 s after its
            // death): the client never had it, and the copy keeps no loot.
            uint32_t k = 0;
            if (p[0] != 4 || size != 5 + 10 || !guarded_read(&k, packet + 5 + 6, 4)) return false;
            auto t = g_twins.find(k);
            if (t == g_twins.end()) return false;
            gone_copy = t->second.copy;
            if (gone_copy && g_lines.size() < 64) {
                // Our server took the corpse before we looted it (7 Oct night: all 7, reason 0x19).
                g_lines.push_back(std::format("Loot: twin 0x{:08X} of copy 0x{:08X} removed by our server (reason "
                                              "0x{:02X}, {} s after we asked for its death): its loot is gone",
                                              k, gone_copy, p[5], (now_ms() - t->second.kill_ms) / 1000));
            }
            if (gone_copy) g_twin_of.erase(gone_copy);
            g_twins.erase(t);
            drop_gone = true;
        } else {
            // Messages about a twin: its loot ones go to the copy, the rest nowhere.
            size_t at = 0;
            if (op == kOpLootDropCharacterRewardListAck && p[0] == 4) {
                at = 1;
            } else if (op == kOpInteractionPreemptionStepSuccessAck || op == kOpInteractionDoStepSuccessAck) {
                at = 8;
            } else if (op == kOpInteractionPreemptionStepFailAck || op == kOpAttackerAck) {
                at = 4;
            }
            if (at && 5 + at + 4 <= size) {
                uint32_t k = 0;
                if (!guarded_read(&k, packet + 5 + at, 4)) return false;
                if (auto t = g_twins.find(k); t != g_twins.end()) {
                    if (!t->second.copy) return true;  // no loot from this one
                    uint32_t error = 0;
                    if (op == kOpInteractionPreemptionStepFailAck && size == 5 + 23 && g_lines.size() < 64) {
                        // who | twin | interaction | error | condition index | origin | tail (P4 §3.2).
                        uint8_t f[23];
                        if (guarded_read(f, packet + 5, sizeof f)) {
                            g_lines.push_back(std::format(
                                "Loot: our server refused twin 0x{:08X} (copy 0x{:08X}): who 0x{:08X} interaction "
                                "0x{:08X} error 0x{:08X} condition {} origin {} tail {:02X} {:02X}",
                                k, t->second.copy, u32_at(f), u32_at(f + 8), u32_at(f + 12), u32_at(f + 16), f[20],
                                f[21], f[22]));
                        }
                    }
                    if (op == kOpInteractionPreemptionStepFailAck && size >= 5 + 16 &&
                        guarded_read(&error, packet + 5 + 12, 4) && error == kErrInteractionCondition &&
                        !t->second.refused_ms) {
                        // Some twins the server will not let us loot (7 Oct night: 2
                        // of 11, our pet then stuck retrying): ask once for the
                        // drop directly, then give up on it (loot_tick).
                        t->second.refused_ms = now_ms();
                        rescue = k;
                        copy = t->second.copy;
                    }
                    if (op == kOpLootDropCharacterRewardListAck) {
                        const size_t items = size > 5 + 5 ? (size - 5 - 5) / 37 : 0;
                        if (g_logged++ < 80 && g_lines.size() < 64) {
                            g_lines.push_back(std::format("Loot: twin 0x{:08X} of copy 0x{:08X} dropped {} items for us",
                                                          k, t->second.copy, items));
                        }
                    }
                    guarded_write(packet + 5 + at, &t->second.copy, 4);
                    if (!rescue) return false;
                }
            }
            if (rescue) {
                // fall through to the rescue below (outside the lock)
            } else {
            auto t = g_twins.find(u32_at(p));
            if (t == g_twins.end()) return false;
            if (op == kOpNotifyHandleDeadAck) t->second.dead = true;
            if (op != kOpRemoveLootableAck || !t->second.copy) return true;  // its HP, death, buffs, actions...
            copy = t->second.copy;
            guarded_write(packet + 5, &copy, 4);
            // Looted: the twin is done with.
            if (g_logged++ < 80 && g_lines.size() < 64) {
                g_lines.push_back(std::format("Loot: copy 0x{:08X} looted (its twin 0x{:08X})", copy, t->first));
            }
            g_twin_of.erase(copy);
            g_twins.erase(t);
            return false;
            }
        }
    }
    if (rescue) {
        Bytes b(6);
        std::memcpy(b.data(), &rescue, 4);
        const bool ok = sniffer_inject_c2s(make_packet(kOpLootingDropFromDeadBodyReq, b));
        log::info("Loot: our server refused to let us loot twin 0x{:08X} (copy 0x{:08X}, condition check); asked for "
                  "its drop directly{}",
                  rescue, copy, ok ? "" : " (NOT sent)");
        return false;
    }
    if (drop_gone) {
        if (gone_copy) no_loot_here(gone_copy);
        return true;
    }
    // Our twin's load: never shown; it dies at once, and its loot is rolled.
    if (credit) {
        log::info("Loot: twin 0x{:08X} of copy 0x{:08X} is on our server; killing it for its loot and experience", kill, copy);
        return true;
    }
    const bool ok = send_kill(kill);
    if (copy) {
        log::info("Loot: twin 0x{:08X} of copy 0x{:08X} is on our server; killing it for its loot{}", kill, copy,
                  ok ? "" : " (KillCheatReq NOT sent; tried again)");
    } else {
        log::info("Loot: late twin 0x{:08X} hidden and killed (no loot from it){}", kill,
                  ok ? "" : " (KillCheatReq NOT sent; tried again)");
    }
    if (!ok) {
        Lock lock;
        if (auto t = g_twins.find(kill); t != g_twins.end()) t->second.kill_ms = 0;  // retried at the next tick
    }
    return true;
}

void loot_rewrite_c2s(uint8_t* packet, uint16_t size) {
    if (!active() || !packet || size < 5 + 8) return;
    uint8_t head[5 + 8];
    if (!guarded_read(head, packet, sizeof head)) return;
    uint16_t op;
    std::memcpy(&op, head, 2);
    if (op == kOpDoFrameEventReq) {
        // The loot itself: after the interaction the looter (we or our pet)
        // "hits" the corpse, its only target; the server gives the items then
        // (31 of 31 real loots, botin-invitado.md, 7 Oct section). With more
        // targets the server wants them in key order: left alone.
        const size_t n = size - 5u;
        if (head[5] != 4 || n < kFirstEntry + kTargetEntry) return;
        // The looter: our player or our pet (a world actor), never a copy.
        const uint32_t attacker = u32_at(head + 6);
        const uint32_t own = capture_own_player_key();
        if (attacker == own && g_any_job) share_blow(packet + 5, n);
        if (attacker != own && (!keys::is_class(attacker, keys::kClassWorld) || keys::is_mod_key(attacker))) return;
        uint32_t target = 0, before = 0;
        if (!guarded_read(&target, packet + 5 + n - kTargetEntry, 4) || !is_valid_enemy_copy_key(target)) return;
        // Exactly one target entry (the loot hit is 1307 B: a longer head).
        if (n >= kFirstEntry + 2 * kTargetEntry &&
            (!guarded_read(&before, packet + 5 + n - 2 * kTargetEntry, 4) || keys::is_actor_key(before))) {
            return;
        }
        Lock lock;
        if (auto t = g_twin_of.find(target); t != g_twin_of.end()) {
            guarded_write(packet + 5 + n - kTargetEntry, &t->second, 4);
        }
        return;
    }
    if (op != kOpInteractionPreemptionStepReq && op != kOpInteractionDoStepReq) return;
    const uint32_t target = u32_at(head + 5 + 4);
    if (!is_valid_enemy_copy_key(target)) return;
    Lock lock;
    if (auto t = g_twin_of.find(target); t != g_twin_of.end()) guarded_write(packet + 5 + 4, &t->second, 4);
}

}  // namespace cdmp::net
