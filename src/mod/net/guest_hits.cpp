#include "mod/game/offsets.h"
#include "mod/net/guest_hits.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>

#include "mod/game/actor_lookup.h"
#include "mod/log.h"
#include "mod/net/aggro_test.h"
#include "mod/net/boss_share.h"
#include "mod/net/enemy_relay.h"
#include "common/boss_guard.h"
#include "common/coop_scaling.h"
#include "common/enemy_load.h"
#include "common/hit_batch.h"
#include "common/keys.h"
#include "mod/net/local_capture.h"
#include "mod/net/loot_twin.h"
#include "mod/net/native_suppress.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/share_state.h"
#include "mod/net/troc_sniffer.h"

namespace cdmp::net {
namespace {

using namespace hit_batch;  // the layouts of these messages, the attack keys

constexpr uint16_t kOpDoFrameEventReq = 2606;
constexpr uint16_t kOpAttackTargetAck = 2692;
constexpr uint16_t kOpApplyActionRestrictionAck = 2147;
constexpr uint16_t kOpOnPostBuffDamagedAck = 2517;       // +0 target | +4 attacker | +0x0C u32 damage x1000
constexpr uint16_t kOpNotifyHandleFatalAck = 2813;       // +0 key | +4 by
constexpr uint16_t kOpApplyBuffAck = 2872;
constexpr uint16_t kOpActorLoadDataAck = 2005;           // u16 len | one record (common/enemy_load.h)
constexpr uint16_t kOpVaryStatCheatReq = 2657;           // u32 key | u32 stat | u8 mode | i32 delta | u8 | u8
constexpr uint16_t kOpKillCheatReq = 2590;               // u32 key | u32 option
constexpr uint16_t kOpDieByRunOutFatalReq = 2645;        // u32 key
constexpr uint16_t kOpAttackByCollisionReq = 2244;  // u32 victim | u32 attacker | u32 0 | vec3 point | vec3 dir |
                                                    // u32 ProjectileInfo | u32 0 (44 B)
// The finishing arrow (hit_batch.h) starts 1.5 m before the enemy at chest
// height, so it flies into it.
constexpr float kArrowLead = 1.5f, kArrowHeight = 1.2f;
std::atomic<bool> g_finish_arrow{false}, g_finish_swing{false}, g_finish_push{false};
std::atomic<float> g_hp_scale{1.0f};
// Duel (minigames.h): the game never lists the other player's copy as a target of our blows
// (a friendly actor here), so our blows near them count (Co-op+'s idea): one per 350 ms, only
// attacks known to hurt.
std::atomic<bool> g_duel_on{false};
std::deque<std::pair<uint64_t, int32_t>> g_duel_out;  // each blow: when, base HP x1000. g_mutex
uint64_t g_duel_last_ms = 0;                          // network thread
// Enemies the other player's blow was applied to lately (own lock, taken alone): a kill of one
// of them is theirs (the game names our player as the killer: their blows go in as ours).
std::mutex g_partner_blow_mutex;
std::map<uint32_t, uint64_t> g_partner_blow;
std::map<uint32_t, uint64_t> g_finished;  // enemy -> when guest_hits_finish hit it; same lock
// Enemy toughness (coop_scaling.h): our native blows to give back, and the
// enemies the other player hit lately. g_mutex.
struct GiveBack {
    uint32_t enemy;
    double hp;
};
std::deque<GiveBack> g_give_back;
std::map<uint32_t, uint64_t> g_guest_engaged;  // enemy -> the other player's last applied blow on it
uint32_t g_give_back_log = 0;
constexpr uint32_t kStatHP = 0x000F4240;
constexpr uint32_t kPuppetPlayer = 0xA010F001;
static_assert(kAarSize == cdmp::game::build_4090::kAarSize && kAarSource == cdmp::game::build_4090::kAarSource,
              "a port moved the restriction's fields: read the others again too (common/hit_batch.h)");
constexpr size_t kTargetEntry = cdmp::game::build_4090::kFrameEventEntry;  // DoFrameEventReq target entry size (game/offsets.h)
constexpr uint8_t kFlagsClean = 0xF7;  // AttackTargetAck +8: a clean blow
constexpr uint8_t kFlagsNoDamage = 0xE3;  // frames that never hurt (pieza4-capturas.md §2.1)
// An attack neither game has learnt counts like the sender's basic attack (guest_base); this is only for
// a sender who has learnt no damage at all.
constexpr double kDefaultBase = 13.0;  // median base of the table (pieza4-capturas.md §6.2)
// The other player's blows are requests to hurt OUR enemies through our own
// server, so they are bounded (security review H6, seguridad-combate.md):
// - HP per blow: about twice the strongest measured base (56 HP) x the
//   highest defence factor seen; their base (their gear) above it is cut;
constexpr double kMaxHitHp = 120.0;
constexpr float kDuelReachM = 3.5f;  // duel: our blow counts when the other player is this close (flat)
// - their copy must be by the enemy: melee 15 m (8 m reach + both copies'
//   playout lag, ~0.6 s at a sprint), arrows (accessor type 1) 80 m; plus
//   twice the test offset [coop] offset_m (their copy is offset here, and the
//   enemy copy they hit was offset over there);
constexpr float kMaxMeleeDistance = 15.0f, kMaxArrowDistance = 80.0f;
// - at most one blow every 50 ms on one enemy and 15 a second in all (one
//   attack's hit frames can be ~90 ms apart; several enemies at once are fine).
constexpr uint64_t kMinHitGapMs = 50;

constexpr uint64_t kArrow = act_key(0xF653A168u, 0);            // the player's usual arrow: 28 HP
constexpr uint64_t kArrowB1 = act_key(0xE912512Du, 3 << 8 | 1);  // another of the player's arrows: 17 HP
constexpr uint64_t kArrowB2 = act_key(0xE912512Du, 6 << 8 | 2);  // 17 HP

// Measured on the host's player over 49 captures (build/research/pieza4/seed_*.csv,
// pieza4-capturas.md §2.3): HP of each attack on a defence-1.0 enemy, and
// each variant's defence (variants with >= 3 samples; 2.0 outliers = crits left out).
struct SeedBase {
    uint64_t act;
    double hp;
};
constexpr SeedBase kSeedBase[] = {
    {kArrow, 28.00},                   {kArrowB1, 17.00},                 {kArrowB2, 17.00},
    {act_key(0xF104F0B7u, 4), 14.00},  {act_key(0x1FBA327Au, 56), 26.83},
    {act_key(0x267BE8EFu, 13), 13.00}, {act_key(0x5A2EA805u, 4), 13.00},  {act_key(0x0F357AC7u, 39), 5.83},
    {act_key(0x0F357AC7u, 24), 7.00},  {act_key(0x0F357AC7u, 49), 14.00}, {act_key(0x267BE8EFu, 11), 7.00},
    {act_key(0xF0CB3CF9u, 6), 12.83},  {act_key(0x70D78997u, 7), 26.83},  {act_key(0xF0CB3CF9u, 8), 14.00},
    {act_key(0x0F357AC7u, 14), 7.00},  {act_key(0xE3D7CB5Au, 31), 39.00}, {act_key(0x26AA9809u, 6), 12.92},
    {act_key(0xE3D7CB5Au, 24), 28.00}, {act_key(0x26AA9809u, 8), 14.00},  {act_key(0x73FA3F0Au, 11), 21.25},
    {act_key(0x2E2C561Au, 13), 5.92},  {act_key(0x2E2C561Au, 23), 28.00}, {act_key(0x787485E3u, 10), 23.00},
    {act_key(0x73FA3F0Au, 10), 16.50}, {act_key(0x8E66A374u, 15), 28.00}, {act_key(0xD2820A30u, 11), 28.00},
    {act_key(0x8E66A374u, 12), 5.33},  {act_key(0xE977E182u, 58), 56.00}, {act_key(0x833586A5u, 7), 42.00},
};
// Attacks that stagger (P(AAR) >= 0.8 in pieza4-capturas.md §2.3): when we
// have no batch of that very attack, the latest batch of any of ours will do.
constexpr uint64_t kSeedStaggers[] = {
    kArrow,                   kArrowB1,                 kArrowB2,                 act_key(0xF104F0B7u, 4),  act_key(0x5A2EA805u, 4),  act_key(0x0F357AC7u, 49),
    act_key(0x0F357AC7u, 39), act_key(0x1FBA327Au, 56), act_key(0x0F357AC7u, 24), act_key(0x267BE8EFu, 13),
    act_key(0x267BE8EFu, 11), act_key(0x70D78997u, 7),  act_key(0xF0CB3CF9u, 8),  act_key(0xF0CB3CF9u, 6),
    act_key(0x0F357AC7u, 14), act_key(0xE3D7CB5Au, 24), act_key(0x26AA9809u, 6),  act_key(0x26AA9809u, 8),
};
bool seed_staggers(uint64_t act) {
    for (uint64_t a : kSeedStaggers) {
        if (a == act) return true;
    }
    return false;
}

struct SeedDefence {
    uint32_t variant;
    double factor;
};
constexpr SeedDefence kSeedDefence[] = {
    {54111, 1.000},   {54109, 1.000},   {1000452, 0.857}, {54139, 1.000},   {1000451, 0.857}, {1000456, 0.857},
    {1002203, 0.857}, {1000450, 0.857}, {50004, 1.000},   {54140, 1.000},   {54122, 1.000},   {54107, 0.857},
    {54117, 1.000},   {54113, 0.857},   {1000244, 1.000}, {54127, 1.000},   {1002263, 0.857}, {50020, 1.000},
    {54121, 1.000},   {54102, 1.000},   {1000246, 0.833}, {54136, 1.013},   {54124, 1.000},   {50019, 0.846},
    {51002, 1.000},   {50008, 1.000},   {50001, 0.846},   {54104, 1.000},   {54126, 0.857},   {50018, 0.846},
    {50017, 0.846},   {50059, 0.821},   {1002205, 1.000}, {50002, 1.000},
};

std::atomic<bool> g_enabled{false};
std::atomic<bool> g_collision{false};  // [coop] guest_hit_collision
std::atomic<bool> g_stagger{false};
std::mutex g_mutex;

bool is_key_shape(uint32_t v) { return keys::is_class(v, keys::kClassWorld) || keys::is_class(v, keys::kClassPlayer); }
bool is_real_enemy(uint32_t key) { return keys::is_game_world_key(key); }
uint64_t now_ms() { return GetTickCount64(); }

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

// ---- what each of our attacks does (learnt from our own blows, also when
// we play alone, and kept in CrimsonTogether_learnt.txt between sessions)
// The votes of one attack never pass this: halved then, so new gear outvotes
// the old base after a few clean blows.
constexpr int kMaxVotes = 20;
struct Attack {
    std::map<int, int> base_votes;  // base HP x10 -> clean blows (the mode wins: crits are x2, 4 %)
    uint32_t clean = 0, no_damage = 0, staggers = 0, blows = 0;
    Bytes ata, aar, buff;  // latest templates; aar and buff from the same server batch
    // What of them lasts into later sessions (hit_batch.h portable_*), or came from CrimsonTogether_learnt.txt.
    Bytes kept_ata, kept_aar, kept_buff;
};
std::map<uint64_t, Attack> g_attacks;
Bytes g_swing;  // the AttackTargetAck of one of our swings, for finish_swing (better_swing)
// Variant -> its defence factor x100 -> blows that gave it, from its first
// blows with an attack we know (seeds as fallback). The mode wins: a crit on
// the first blow made one type 1.72 instead of 0.86 (live test, 6 Oct).
constexpr int kDefenceVotes = 9;
std::map<uint32_t, std::map<int, int>> g_defence;

// After a change of our gear, the attacks learnt before it, not rescaled yet,
// and the new/old ratios of the clean blows seen since: two that agree are
// the change of our attack, applied to every one of those attacks at once
// (a crit, x2, never agrees with a normal blow).
bool g_gear_changed = false;
std::set<uint64_t> g_stale;
std::deque<double> g_gear_ratios;
constexpr double kRatioAgree = 0.05, kRatioSame = 0.03;

int votes_of(const std::map<int, int>& votes) {
    int n = 0;
    for (const auto& [v, c] : votes) n += c;
    return n;
}

struct PendingBlow {  // a DoFrameEventReq of ours waiting for its AttackTargetAcks
    uint64_t act = 0;
    std::vector<uint32_t> targets;
    uint64_t ms = 0;
};
std::deque<PendingBlow> g_pending;
struct LastBlow {  // per enemy: our last blow on it, to pair its AAR / damage
    uint64_t act = 0;
    uint8_t flags = 0;
    uint64_t ms = 0;
};
std::map<uint32_t, LastBlow> g_last_blow;
struct PendingAar {  // a restriction of ours waiting for its hit buff (the next packet, pieza4-tambaleo.md §4.1)
    uint64_t act = 0, ms = 0;
    Bytes aar;
};
PendingAar g_pending_aar;
LayoutCheck g_attack_layout, g_stagger_layout;
uint64_t g_last_stagger_act = 0;  // the attack of the latest complete staggering batch
uint64_t g_server_ms = 0, g_server_ms_at = 0;  // latest server game clock (ApplyBuffAck +0x39), when seen

// ---- owner side
std::map<uint32_t, uint64_t> g_cheated;  // enemy -> when we last sent it a VaryStatCheatReq
struct Finishing {  // a lethal blow sent as 1 HP + a hit of our player, waiting for the death
    uint64_t ms = 0;     // the last hit
    uint32_t hits = 0;   // sent so far
    bool fatal = false;  // the enemy was left "fatal" (0 HP): fall back to DieByRunOutFatalReq
};
std::map<uint32_t, Finishing> g_finishing;  // never a boss: its stage ends it
// Where the other player's last blow on each enemy of ours came from. g_mutex
struct GuestAim {
    proto::Vec3 from, at;              // their real place and the enemy's, at that blow
    std::optional<proto::Quat> rot;    // the enemy's
    uint64_t ms = 0, finisher_ms = 0;  // the blow; our last finishing hit for it
    bool copy_here = false;
    Bytes blow;                        // [coop] finish_push: that blow's (apply_hit)
};
std::map<uint32_t, GuestAim> g_aims;
constexpr uint64_t kAimMs = 5000, kFinisherAnswerMs = 1000;
std::map<uint32_t, enemy_load::Origin> g_origins;  // what placed each enemy of ours (its load)
std::map<uint32_t, Boss> g_bosses;          // the bosses of ours that either of us hit
uint32_t g_next_instance = 0;
uint64_t g_applied = 0, g_learnt_log = 0, g_sent_log = 0, g_refused_log = 0;
// Network thread (apply_hit): the bounds above.
RateLimit g_hit_rate{15.0, 15.0};
DownToOne g_down;  // finish_natively
std::map<uint32_t, uint64_t> g_last_hit;  // enemy -> when the other player's last blow on it was applied
uint64_t g_no_reaction = 0;  // blows applied with no reaction to show
std::map<uint32_t, uint64_t> g_last_act;  // enemy -> that blow's attack (act_key): only a repeat of it is too soon
std::deque<proto::GameEvent> g_out;
std::map<uint32_t, uint64_t> g_collision_ms;  // copy -> our last collision hit passed on

std::vector<uint32_t> targets_of(const uint8_t* p, size_t n) {
    std::vector<uint32_t> out;
    for (size_t k = 1; k <= 30 && n >= k * kTargetEntry + kFrameHead; ++k) {
        const uint32_t key = u32_at(p + n - k * kTargetEntry);
        if (!is_key_shape(key)) break;
        out.push_back(key);
    }
    return out;
}

double seed_factor(uint32_t variant) {
    for (const auto& s : kSeedDefence) {
        if (s.variant == variant) return s.factor;
    }
    return 0;
}

// Caller holds g_mutex.
double factor_locked(uint32_t variant) {
    if (auto f = g_defence.find(variant); f != g_defence.end() && !f->second.empty()) return mode_of(f->second) / 100.0;
    const double s = seed_factor(variant);
    return s > 0 ? s : 1.0;
}

// Base HP of an attack on a defence-1.0 enemy, learnt by us; 0 if unknown. Caller holds g_mutex.
double learnt_base_locked(uint64_t act) {
    auto a = g_attacks.find(act);
    if (a == g_attacks.end() || a->second.base_votes.empty()) return 0;
    const auto best = std::max_element(a->second.base_votes.begin(), a->second.base_votes.end(),
                                       [](const auto& x, const auto& y) { return x.second < y.second; });
    return best->first / 10.0;
}

double seed_base(uint64_t act) {
    for (const auto& s : kSeedBase) {
        if (s.act == act) return s.hp;
    }
    return 0;
}

std::string act_text(uint64_t act) {
    return std::format("{:08X}/{}", static_cast<uint32_t>(act >> 32), static_cast<uint32_t>(act));
}

Bytes packet(uint16_t op, const uint8_t* payload, size_t n) {
    Bytes p(5 + n);
    const uint16_t len = static_cast<uint16_t>(n);
    std::memcpy(p.data(), &op, 2);
    p[2] = 0;
    std::memcpy(p.data() + 3, &len, 2);
    std::memcpy(p.data() + 5, payload, n);
    return p;
}

bool is_boss(uint32_t enemy) { return enemy_load::is_excluded_variant(enemy_variant(enemy)); }

// Why the other player's blow on this boss of ours may not land now; nullptr: it may. Network thread.
const char* boss_refuses(uint32_t enemy, int64_t hp, uint64_t now) {
    const bool cutscene = boss_cutscene();       // before our lock
    const char* state = boss_protected(enemy);  // read for the log either way
    std::lock_guard lock(g_mutex);
    const auto b = g_bosses.find(enemy);
    const char* why = boss_refusal(story_shared(), cutscene, hp, b != g_bosses.end() && b->second.invulnerable(now));
    return why ? why : boss_story_bosses() ? state : nullptr;
}

// How far the nearest copy here is from our player, m; < 0: none here or not readable. A dead one
// reads the map origin, so it is never near.
float nearest_copy_m(uint32_t own) {
    const auto us = game::actor_world_position(own);
    if (!us) return -1;
    float best = -1;
    for (const uint32_t copy : enemy_copies_here()) {
        if (suppress_is_person_copy(copy)) continue;  // a townsperson is not a missed blow
        const auto at = game::actor_world_position(copy);
        if (!at) continue;
        const float d = std::hypot(at->x - us->x, at->y - us->y, at->z - us->z);
        if (best < 0 || d < best) best = d;
    }
    return best;
}

// Blows that never become a GuestHit, so a session's log tells which attack does nothing in the other
// world: another request of ours that names a copy here (a grab, a skill), and a blow of ours close to a
// copy that names none (it missed, or our server picks its targets and has no copy) or came in parts.
// Sniffer writer thread only.
// shortcut: "close" is 10 m, so plain misses in a fight show too: compare with the "we hit" lines.
constexpr float kNearCopyM = 10.0f;
void log_unsent(uint16_t op, const uint8_t* p, size_t n) {
    static std::set<uint16_t> s_ops;
    static std::map<uint64_t, std::pair<uint32_t, uint32_t>> s_acts;  // blows that named a copy | logged naming none
    static uint32_t s_none = 0, s_parts = 0;
    if (op != kOpDoFrameEventReq) {
        if (op == kOpAttackByCollisionReq) return;  // on_collision logs every one
        if (s_ops.size() >= 20 || s_ops.count(op)) return;
        const auto here = enemy_copies_here();  // any 4 bytes may look like a copy's key: only one that is here
        if (here.empty()) return;
        if (const uint32_t copy = find_u32(p, n, [&](uint32_t v) { return std::ranges::find(here, v) != here.end(); })) {
            s_ops.insert(op);
            log::info("Piece 4: our request {} ({} B) names the copy 0x{:08X}: not a blow we pass on", op, n, copy);
        }
        return;
    }
    const uint32_t own = capture_own_player_key();
    if (!own) return;
    const auto head = frame_head(p, n);
    if (!head) {
        if (!n || p[0] == 4 || s_parts >= 6) return;
        const float d = nearest_copy_m(own);
        if (d < 0 || d > kNearCopyM) return;
        ++s_parts;
        log::info("Piece 4: a blow came in parts (part {}, {} B) {:.1f} m from a copy: not passed on", p[0], n, d);
        return;
    }
    if (u32_at(p + 1) != own) return;
    const auto targets = targets_of(p, n);
    if (!may_be_blow(head->tag, targets.size())) return;  // no miss, and it would use up the lines below
    auto& [named, none] = s_acts[head->act];
    if (std::ranges::any_of(targets, is_enemy_copy_key)) {
        ++named;
        return;
    }
    // Our own second blow for a kill with credit (loot_twin.cpp, share_blow): on our server's enemy, no miss.
    if (!targets.empty() && std::ranges::all_of(targets, loot_made_this_kill)) return;
    if (none >= 3 || s_none >= 80) return;  // a few of each attack
    const float d = nearest_copy_m(own);
    if (d < 0 || d > kNearCopyM) return;
    ++none, ++s_none;
    log::info("Piece 4: our attack {} named no copy, {:.1f} m from one ({} B, accessor type {}, tag {}, {} other "
              "target(s){}; {} of its blows named one so far)",
              act_text(head->act), d, n, head->type, head->tag, targets.size(),
              targets.empty() ? std::string() : std::format(", one is 0x{:08X}", targets.front()), named);
}

// Our client's collision report on a copy (hit_batch.h), logged whether or not it goes on. Sniffer writer thread.
void on_collision(const uint8_t* p, size_t n) {
    if (n != hit_batch::kCollisionReqSize) return;
    const uint32_t copy = u32_at(p), attacker = u32_at(p + hit_batch::kCollisionReqAttacker),
                   projectile = u32_at(p + hit_batch::kCollisionReqProjectile);
    if (!is_enemy_copy_key(copy)) return;
    const uint32_t own = capture_own_player_key();
    static uint32_t s_ours = 0, s_others = 0;  // apart: a burst of others' collisions must not hide ours
    std::lock_guard lock(g_mutex);
    Bytes ev = hit_batch::collision_guest_hit(p, n, own, learnt_base_locked(act_key(projectile, 0)));
    const bool send = g_collision && !ev.empty() && g_out.size() < 64 &&
                      hit_batch::collision_due(g_collision_ms[copy], now_ms());
    if (send) g_out.push_back({proto::EventKind::GuestHit, std::move(ev)});
    if (own && attacker == own ? s_ours++ < 40 : s_others++ < 20) {
        log::info("Piece 4: a collision hit on the copy 0x{:08X} by 0x{:08X} (we are 0x{:08X}, ProjectileInfo "
                  "0x{:08X}): {}", copy, attacker, own, projectile, send ? "passed on" : "not passed on");
    }
}

// A blow on a copy whose attacker is not our player (a horse, a companion, a thrown body?): never passed on. Logged
// once per attacker, to know whether any of them is ours. Sniffer writer thread only.
void log_other_blow(uint32_t attacker, const std::vector<uint32_t>& targets) {
    static std::set<uint32_t> s_seen;
    const auto copy = std::ranges::find_if(targets, is_enemy_copy_key);
    if (copy == targets.end() || is_enemy_copy_key(attacker) || s_seen.size() >= 12 || !s_seen.insert(attacker).second) {
        return;
    }
    log::info("Piece 4: a blow by 0x{:08X} (not our player; our horse is 0x{:08X}) names the copy 0x{:08X}: not "
              "passed on", attacker, capture_horse_present(), *copy);
}

// A blow of ours on a boss, noted under g_mutex and checked after it: boss_protected reads the game and logs.
struct BossBlow {
    uint32_t key = 0;  // 0: none
    uint32_t hp = 0;   // what it took off, x1000; 0 on the message that names the blow
    bool dry = false;  // two blows before it took nothing
};

// To check the read in a session's log. Sniffer writer thread, g_mutex not held.
void check_boss(const BossBlow& blow) {
    if (!blow.key) return;
    const char* why = boss_protected(blow.key);
    // Two of our blows took nothing, and it says nothing keeps them off.
    if (blow.dry && !why) {
        log::info("Boss: 0x{:08X}: our blows take nothing off it, yet its state reads open", blow.key);
    }
    // The other side: a blow of ours hurt it while its state reads protected. The killing blow reads dead: no news.
    static int told = 0;
    if (blow.hp && why && why != boss::kDead && told < 20) {
        ++told;
        log::info("Boss: 0x{:08X}: our blow took HP off it, yet its state reads: {}", blow.key, why);
    }
}

// Our server learns of a blow ~9 ms after our DoFrameEventReq (pieza4-capturas.md §4.1).
void on_attack_target(const uint8_t* p, size_t n, uint32_t own, BossBlow& noted) {
    const uint32_t target = u32_at(p), attacker = u32_at(p + 4);
    if (attacker != own || !is_real_enemy(target) || n < 0x30) return;
    const uint64_t t = now_ms();
    const uint8_t flags = p[8];
    if (flags != kFlagsNoDamage && is_boss(target)) {
        Boss& boss = g_bosses[target];
        boss.our_blow(t);
        noted = {target, 0, boss.dry == 3};
    }
    // Both messages name the attack: quick blows overlap, and it tells whether we read it right.
    const bool known = is_attack_target(p, n);
    const uint64_t act = known ? act_of(p + kAtaAccessor) : 0;
    bool ours = false;  // a blow of ours on it just before
    for (auto it = g_pending.rbegin(); it != g_pending.rend(); ++it) {
        if (t - it->ms > 250) break;
        if (std::find(it->targets.begin(), it->targets.end(), target) == it->targets.end()) continue;
        ours = true;
        if (!known || it->act != act) continue;
        if (g_attack_layout.saw(true)) {
            log::info("Piece 4: our attacks are read right in the game's messages (the first one: {})", act_text(act));
        }
        Attack& a = g_attacks[act];
        ++a.blows;
        if (flags == kFlagsNoDamage) ++a.no_damage;
        // An attack we have no damage for counts like our basic one in the other player's world: what our own
        // game says of it (F7 clean, 84 blocked, 87 and E3 nothing) tells why.
        static std::set<std::pair<uint64_t, uint8_t>> s_flags;
        if (a.base_votes.empty() && s_flags.size() < 40 && s_flags.insert({act, flags}).second) {
            log::info("Piece 4: our blow {} (no damage learnt yet) came back with flags {:02X}", act_text(act), flags);
        }
        a.ata.assign(p, p + n);
        if (auto k = portable_ata(p, n)) a.kept_ata = std::move(*k);
        if (better_swing(a.ata, g_swing)) g_swing = a.ata;
        g_last_blow[target] = {act, flags, t};
        return;
    }
    if (ours && g_attack_layout.saw(false)) {
        log::warn("Piece 4: the game's AttackTargetAck ({} B) does not name the attack of our blows: the game's "
                  "messages changed. We learn neither our damage nor staggers: the other player's blows take the "
                  "measured or default damage and our enemies do not react to them", n);
    }
}

void on_restriction(const uint8_t* p, size_t n, uint32_t own) {
    auto b = g_last_blow.find(u32_at(p));
    if (b == g_last_blow.end() || now_ms() - b->second.ms > 50) return;
    const uint32_t source = restriction_source(p, n);
    if (source && source != own) return;  // somebody else's blow on it
    // Not as we know it, or the last one never got its hit buff.
    if ((!source || !g_pending_aar.aar.empty()) && g_stagger_layout.saw(false)) {
        log::warn("Piece 4: the game's restriction ({} B) and its hit buff do not match as they should: the game's "
                  "messages changed. No staggers between the two games", n);
    }
    if (!source) return;
    ++g_attacks[b->second.act].staggers;
    // Kept only with its hit buff: without it the client skips the stagger (live test R1).
    g_pending_aar = {b->second.act, now_ms(), Bytes(p, p + n)};
}

void on_buff(const uint8_t* p, size_t n) {
    if (n != kBuffSize) return;
    uint64_t server_ms;
    std::memcpy(&server_ms, p + kBuffServerMs, 8);
    if (server_ms) g_server_ms = server_ms, g_server_ms_at = now_ms();
    if (now_ms() - g_pending_aar.ms > 50 || !pairs(g_pending_aar.aar, p, n)) return;
    Attack& a = g_attacks[g_pending_aar.act];
    a.aar = std::move(g_pending_aar.aar);
    a.buff.assign(p, p + n);
    if (Bytes r = a.aar, b = a.buff; portable_stagger(r, b)) a.kept_aar = std::move(r), a.kept_buff = std::move(b);
    g_last_stagger_act = g_pending_aar.act;
    if (g_stagger_layout.saw(true)) {
        log::info("Piece 4: learnt how our blow {} staggers an enemy (buff {}): the other player's can now too",
                  act_text(g_pending_aar.act), u32_at(p + kBuffId));
    }
    g_pending_aar = {};
}

// Caller holds g_mutex: one clean blow's new/old ratio after a gear change.
void on_gear_ratio(double ratio) {
    if (!std::isfinite(ratio) || ratio <= 0) return;
    g_gear_ratios.push_back(ratio);
    while (g_gear_ratios.size() > 6) g_gear_ratios.pop_front();
    double r = 0;
    for (size_t i = 0; i + 1 < g_gear_ratios.size() && !r; ++i) {
        for (size_t j = i + 1; j < g_gear_ratios.size() && !r; ++j) {
            const double x = g_gear_ratios[i], y = g_gear_ratios[j];
            if (std::fabs(x - y) <= kRatioAgree * std::max(x, y)) r = (x + y) / 2;
        }
    }
    if (!r) return;
    size_t rescaled = 0;
    if (std::fabs(r - 1.0) > kRatioSame) {
        for (uint64_t act : g_stale) {
            auto it = g_attacks.find(act);
            if (it == g_attacks.end() || it->second.base_votes.empty()) continue;
            // The old base, scaled, with few votes: its own blows confirm it.
            const int base = static_cast<int>(std::lround(mode_of(it->second.base_votes) * r));
            it->second.base_votes = {{std::clamp(base, 1, learnt::kMaxBaseX10), 2}};
            ++rescaled;
        }
    }
    log::info("Piece 4: our gear changed: our attacks now do x{:.2f}{}", r,
              rescaled ? std::format(" ({} learnt attacks rescaled)", rescaled) : std::string(" (the same)"));
    g_gear_changed = false;
    g_stale.clear();
    g_gear_ratios.clear();
}

void on_damaged(const uint8_t* p, size_t n, uint32_t own, BossBlow& noted) {
    if (n < 0x10 || u32_at(p + 4) != own) return;
    const uint32_t target = u32_at(p);
    if (const auto boss = g_bosses.find(target); boss != g_bosses.end()) {
        boss->second.our_damage(u32_at(p + 0x0C));
        if (u32_at(p + 0x0C)) noted = {target, u32_at(p + 0x0C), false};
    }
    auto b = g_last_blow.find(target);
    if (b == g_last_blow.end() || now_ms() - b->second.ms > 100) return;
    if (b->second.flags != kFlagsClean) {
        static uint32_t s_odd = 0;
        if (b->second.flags && learnt_base_locked(b->second.act) <= 0 && s_odd++ < 30) {
            log::info("Piece 4: our blow {} (flags {:02X}) did {:.1f} hp: not a clean blow, not learnt",
                      act_text(b->second.act), b->second.flags, u32_at(p + 0x0C) / 1000.0);
        }
        return;
    }
    const double hp = u32_at(p + 0x0C) / 1000.0;
    const uint32_t variant = enemy_variant(target);
    if (hp <= 0 || !variant) return;
    const uint64_t act = b->second.act;
    Attack& a = g_attacks[act];
    const double known = learnt_base_locked(act);
    const double ref = known > 0 ? known : seed_base(act);
    const auto d = g_defence.find(variant);
    const int defence_votes = d != g_defence.end() ? votes_of(d->second) : 0;
    const bool factor_known = defence_votes > 0 || seed_factor(variant) > 0;
    double base = 0;
    if (ref > 0 && defence_votes < kDefenceVotes && seed_factor(variant) <= 0 && !g_gear_changed) {
        // This type's defence, from an attack we know (1.0 or ~0.86 in practice).
        // Not right after a gear change: our own change would pass for its defence.
        const double f = hp / ref;
        if (f >= learnt::kMinDefence && f <= learnt::kMaxDefence) {
            auto& votes = g_defence[variant];
            const bool first = votes.empty();
            ++votes[static_cast<int>(std::lround(f * 100))];
            if (first && g_learnt_log++ < 50) log::info("Piece 4: enemy type {} has defence {:.3f}", variant, f);
        }
        base = ref;
    } else if (factor_known) {
        base = hp / factor_locked(variant);
    } else {
        base = hp;  // nothing known: assume defence 1.0
    }
    if (g_gear_changed && factor_known && known > 0 && g_stale.count(act)) on_gear_ratio(base / known);
    const bool fresh = a.base_votes.empty();
    ++a.base_votes[static_cast<int>(std::lround(base * 10))];
    if (votes_of(a.base_votes) > kMaxVotes) {
        for (auto& [value, count] : a.base_votes) count /= 2;
        std::erase_if(a.base_votes, [](const auto& v) { return v.second == 0; });
    }
    ++a.clean;
    b->second.flags = 0;  // one damage per blow
    if (fresh && g_learnt_log++ < 50) {
        log::info("Piece 4: learnt our attack {}: {:.1f} hp on a defence-1.0 enemy", act_text(act), base);
    }
}

// VaryStatCheatReq mode 0: whole HP lost (or given back) with our player as the source (live test V2).
bool vary_hp(uint32_t enemy, int32_t delta) {
    uint8_t b[15] = {};
    std::memcpy(b, &enemy, 4);
    std::memcpy(b + 4, &kStatHP, 4);
    std::memcpy(b + 9, &delta, 4);
    return sniffer_inject_c2s(packet(kOpVaryStatCheatReq, b, sizeof b));
}

// The finishing blow: a collision owned by our player, pushing the enemy
// away from the other player's copy (finisher_dir), so the kill is a normal one (skill XP,
// challenges; KillCheatReq and the "fatal" run-out give none).
bool send_collision(uint32_t enemy, bool arrow) {
    const uint32_t own = capture_own_player_key();
    const auto at = game::actor_world_position(enemy);
    std::optional<proto::Vec3> from;
    {
        std::lock_guard lock(g_mutex);
        if (const auto a = g_aims.find(enemy); a != g_aims.end() && now_ms() - a->second.ms < kAimMs) {
            from = a->second.from;  // where their player really stood, not our own
            a->second.finisher_ms = now_ms();
        }
    }
    if (!from) from = game::actor_world_position(kPuppetPlayer);
    if (!from) from = game::actor_world_position(own);
    if (!own || !at || !from) return false;
    uint8_t b[44] = {};
    const proto::Vec3 way = finisher_dir(*from, *at, arrow);
    const float dir[3] = {way.x, way.y, way.z};
    const float point[3] = {at->x - (arrow ? dir[0] * kArrowLead : 0.0f), at->y + (arrow ? kArrowHeight : 1.0f),
                            at->z - (arrow ? dir[2] * kArrowLead : 0.0f)};
    const uint32_t projectile = arrow ? kArrowProjectile : kCollisionProjectile;
    std::memcpy(b, &enemy, 4);
    std::memcpy(b + 4, &own, 4);
    std::memcpy(b + 12, point, sizeof point);
    std::memcpy(b + 24, dir, sizeof dir);
    std::memcpy(b + 36, &projectile, 4);
    return sniffer_inject_c2s(packet(kOpAttackByCollisionReq, b, sizeof b));
}

// Down to 1 HP with our player as the source (never 0: that leaves it "fatal"), then the
// hit, which kills it as a normal kill (motive 8, skill XP, loot). Both respect the HP the game
// lets it fall to (pendiente-jefes.md §1.4). `hp`: x1000, as last seen. Network thread.
bool finish_natively(uint32_t enemy, int64_t hp, bool arrow) {
    const int32_t above_one = static_cast<int32_t>((hp - 1) / 1000);
    const uint64_t now = now_ms();
    bool ok = true;
    if (above_one > 0 && !g_down.on_its_way(enemy, now)) {
        ok = vary_hp(enemy, -above_one);
        if (ok) g_down.sent[enemy] = now;
    }
    return send_collision(enemy, arrow) && ok;
}

void on_fatal(const uint8_t* p, size_t n) {
    // VaryStatCheatReq down to 0 (its HP was not known) leaves the enemy
    // "fatal" (stunned) and the game only finishes it ~5 s later with
    // DieByRunOutFatalReq (live test V2, capture 114648), which gives no XP:
    // finish_survivors hits it now, and sends the run-out if it does not die.
    // The game never does this on its own (0 "fatal" in 49 captures), so only
    // for enemies we just hurt. Caller holds g_mutex.
    if (n < 8) return;
    const uint32_t key = u32_at(p);
    auto c = g_cheated.find(key);
    if (c == g_cheated.end() || now_ms() - c->second > 1500) return;
    g_cheated.erase(c);
    g_finishing[key] = {0, 0, true};
    log::info("Piece 4: enemy 0x{:08X} left stunned at 0 hp by the other player's blow: finishing it", key);
}

// Network thread, every loop: lethal blows that did not kill yet.
void finish_survivors() {
    // Paused, nothing moves: the hit still waits to go out, and so would these (copias-sin-dano-7oct.md §6 B2).
    if (puppet_local_paused()) return;
    std::vector<std::pair<uint32_t, Finishing>> due;
    {
        std::lock_guard lock(g_mutex);
        const uint64_t now = now_ms();
        for (auto it = g_finishing.begin(); it != g_finishing.end();) {
            const Finish next = next_finish(it->second.hits, now - it->second.ms);
            if (next != Finish::Wait) due.emplace_back(it->first, it->second);
            if (next == Finish::Hit) ++it->second.hits, it->second.ms = now;
            it = next == Finish::Cheat ? g_finishing.erase(it) : std::next(it);
        }
    }
    for (const auto& [enemy, f] : due) {
        const auto state = capture_enemy_state(enemy);
        if (state.dead) continue;
        if (f.hits < kFinishHits) {
            // The second one is the collision, a volume right on it: an arrow at chest height passes over
            // an enemy that lies on the ground.
            const bool ok = finish_natively(enemy, state.hp, f.hits == 0 && g_finish_arrow);
            if (f.hits) {
                log::info("Piece 4: enemy 0x{:08X} survived the finishing blow: a second one{}", enemy,
                          ok ? "" : " (NOT sent)");
            }
            continue;
        }
        enemy_load::Origin origin;
        {
            std::lock_guard lock(g_mutex);
            if (const auto o = g_origins.find(enemy); o != g_origins.end()) origin = o->second;
        }
        const bool fighting = enemy_hostile_in_combat(enemy);
        if (!may_cheat(origin, f.fatal, fighting) || enemy_is_civilian(enemy)) {
            // One left stunned: ~5 s later, by itself (on_fatal).
            log::info("Piece 4: enemy 0x{:08X} survived both finishing blows and {}: {}", enemy,
                      fighting || f.fatal ? "may belong to a quest" : "is not fighting us",
                      f.fatal ? "our own game ends it" : "left at 1 hp for the next blow");
            continue;
        }
        uint8_t b[8] = {};
        std::memcpy(b, &enemy, 4);
        const bool ok = f.fatal ? sniffer_inject_c2s(packet(kOpDieByRunOutFatalReq, b, 4))
                                : sniffer_inject_c2s(packet(kOpKillCheatReq, b, sizeof b));
        log::info("Piece 4: enemy 0x{:08X} survived both finishing blows: {}{}", enemy,
                  f.fatal ? "DieByRunOutFatalReq" : "KillCheatReq", ok ? "" : " (NOT sent)");
    }
}

// GuestHits wait for the playout delay of the other player's copy, so the
// enemy reacts when the copy's blow lands on screen, not ~300 ms before it.
DelayedBlows g_delayed;  // network thread

}  // namespace

void apply_hit(const proto::GameEvent& ev);

size_t guest_hits_aim_s2c(uint8_t* packet, size_t size) {
    constexpr uint16_t kSize = 219;  // a projectile's
    if (size != 5 + kSize) return 0;
    uint16_t op = 0, len = 0;
    std::memcpy(&op, packet, 2);
    std::memcpy(&len, packet + 3, 2);
    if (op != kOpAttackTargetAck || len != kSize) return 0;
    const uint32_t own = capture_own_player_key();
    const uint32_t enemy = finisher_target(packet + 5, kSize, own);
    if (!enemy) return 0;
    const bool collision = u32_at(packet + 5 + kAtaAccessor + 9) == kCollisionProjectile;  // the arrow's own stays
    const bool swing_wanted = g_finish_swing && collision;
    GuestAim a;
    Bytes swing;
    {   // the game's NetworkThread: only these copies under our lock, no game reads
        std::lock_guard lock(g_mutex);
        const auto it = g_aims.find(enemy);
        if (it == g_aims.end() || !it->second.finisher_ms || now_ms() - it->second.finisher_ms >= kFinisherAnswerMs) {
            return 0;
        }
        a = it->second;
        if (swing_wanted) swing = g_swing;
    }
    Bytes ata(packet + 5, packet + size);
    const Bytes old = ata;
    // Its yaw stays the server's: whether our finisher turns its target, and which way, is not known (logged below),
    // and the host's screen, the better of the two, does not change on a guess.
    if (!aim(ata, a.from, a.at, a.rot, /*turns=*/false)) return 0;
    const bool softened = g_finish_push && collision && soften_knock(ata, a.blow);
    bool swung = false;
    if (auto s = swing_at(std::move(swing), enemy, own, a.from, a.at, a.rot); s && s->size() <= kSize) {
        ata = std::move(*s);
        swung = true;
    }
    if (a.copy_here) {  // theirs, not ours: also not learnt as an attack of ours
        put(ata, 4, kPuppetPlayer);
        if (!swung) {
            for (const size_t at : {kAtaAccessor + 1, kAtaAccessor + 19}) {  // a projectile's owner and shooter
                if (u32_at(ata.data() + at) == own) put(ata, at, kPuppetPlayer);
            }
        }
    }
    const auto sent = static_cast<uint16_t>(ata.size());
    std::memcpy(packet + 3, &sent, 2);
    std::memcpy(packet + 5, ata.data(), sent);
    static uint32_t s_log = 0;  // this thread only
    if (s_log < 20) {
        ++s_log;
        const auto side = [](const Bytes& b) {  // where the attacker stands, from the target
            const auto from = vec3_at(b, kAtaOrigin), to = vec3_at(b, kAtaTargetPos);
            return std::format("({:.2f}, {:.2f})", from.x - to.x, from.z - to.z);
        };
        const auto push = [](const Bytes& b) {
            const auto v = vec3_at(b, kAtaPush);
            return std::format("({:.2f}, {:.2f})", v.x, v.z);
        };
        float was = 0, is = 0;
        std::memcpy(&was, old.data() + kAtaAngle, 4);
        std::memcpy(&is, ata.data() + kAtaAngle, 4);
        const auto hit = vec3_at(old, kAtaTargetPos);
        float yaw = 0, knock[2] = {}, knock_was[2] = {};  // speed, factor
        std::memcpy(&yaw, ata.data() + kAtaYaw, 4);
        std::memcpy(knock, ata.data() + kAtaKnock, sizeof knock);
        std::memcpy(knock_was, old.data() + kAtaKnock, sizeof knock_was);
        log::info("Piece 4: finishing hit on 0x{:08X} turned to come from them: push x,z {} -> {}, angle {:.2f} -> "
                  "{:.2f}, attacker x,z {} -> {}, its target position {:.1f} m from the enemy, flags 0x{:02X} turn {} "
                  "yaw {:.2f}, attack 0x{:08X}, +0x41 {:.2f} -> {:.2f}, +0x45 {:.2f} -> {:.2f}, levels {}/{}/{}{}{}{}",
                  enemy, push(old), push(ata), was, is, side(old), side(ata),
                  std::hypot(hit.x - a.at.x, hit.y - a.at.y, hit.z - a.at.z), ata[kAtaFlags], ata[kAtaYawSet], yaw,
                  u32_at(ata.data() + kAtaHash), knock_was[0], knock[0], knock_was[1], knock[1], ata[0x65], ata[0x66],
                  ata[0x6C],
                  !softened || swung ? ""
                  : a.blow.empty()   ? " [finish_push: their attack never seen here]"
                                     : " [finish_push]",
                  swung ? " [finish_swing: sent as our own swing]"
                        : swing_wanted ? " [finish_swing: no swing of ours to use yet]" : "",
                  a.copy_here ? "" : " [their copy is not here: still in our name]");
    }
    return 5 + ata.size();
}

bool guest_hits_finish(uint32_t enemy) {
    const uint64_t now = now_ms();
    const auto state = capture_enemy_state(enemy);
    if (!is_real_enemy(enemy) || state.dead || state.hp <= 0 || g_down.on_its_way(enemy, now) ||
        puppet_local_paused() || boss_cutscene()) {
        return false;
    }
    {   // A blow of either of us just now: this HP may not count it yet, and both would add up to its last.
        std::lock_guard lock(g_mutex);
        if (is_boss(enemy) && !g_bosses[enemy].may_finish(now)) return false;
        g_aims.erase(enemy);  // our own finisher keeps our own direction
        for (const auto& blow : g_pending) {
            if (now_ms() - blow.ms <= 250 && std::ranges::count(blow.targets, enemy)) return false;
        }
    }
    const bool ok = finish_natively(enemy, state.hp, false);  // the collision: nothing here checks for a miss
    if (ok) {
        g_down.sent[enemy] = now;  // at 1 HP already: one hit at a time too
        std::lock_guard lock(g_partner_blow_mutex);
        std::erase_if(g_finished, [&](const auto& f) { return now - f.second >= kLandsMs; });
        g_finished[enemy] = now;
    }
    log::info("Piece 4: finishing our enemy 0x{:08X} ({:.0f} hp) with a hit of our own{}", enemy, state.hp / 1000.0,
              ok ? "" : " (NOT sent)");
    return ok;
}

void guest_hits_learnt_get(LearntCombat& out) {
    std::lock_guard lock(g_mutex);
    for (const auto& [act, a] : g_attacks) {
        if (!a.blows && a.base_votes.empty()) continue;
        auto& o = out.attacks[act];
        o.base_votes = a.base_votes;
        o.clean = a.clean, o.no_damage = a.no_damage, o.staggers = a.staggers, o.blows = a.blows;
        o.ata = a.kept_ata, o.aar = a.kept_aar, o.buff = a.kept_buff;
    }
    out.last_stagger = g_last_stagger_act;
    for (const auto& [variant, votes] : g_defence) {
        if (!votes.empty()) out.defence[variant] = mode_of(votes) / 100.0;
    }
}

void guest_hits_learnt_put(const LearntCombat& in) {
    std::lock_guard lock(g_mutex);
    // What this session learnt already wins.
    for (const auto& [act, a] : in.attacks) {
        Attack& mine = g_attacks[act];
        if (mine.kept_ata.empty()) mine.kept_ata = a.ata;
        if (mine.kept_aar.empty()) mine.kept_aar = a.aar, mine.kept_buff = a.buff;
        if (mine.blows || !mine.base_votes.empty()) continue;
        mine.base_votes = a.base_votes;
        mine.clean = a.clean, mine.no_damage = a.no_damage, mine.staggers = a.staggers, mine.blows = a.blows;
    }
    if (!g_last_stagger_act) g_last_stagger_act = in.last_stagger;
    for (const auto& [variant, f] : in.defence) {
        auto& votes = g_defence[variant];
        if (votes.empty()) votes[static_cast<int>(std::lround(f * 100))] = learnt::kKeptVotes;
    }
}

void guest_hits_on_gear_change() {
    std::lock_guard lock(g_mutex);
    g_gear_changed = true;
    g_gear_ratios.clear();
    for (const auto& [act, a] : g_attacks) {
        if (!a.base_votes.empty()) g_stale.insert(act);
    }
}

void guest_hits_set_finish_arrow(bool on) { g_finish_arrow = on; }
void guest_hits_set_finish_swing(bool on) { g_finish_swing = on; }
void guest_hits_set_finish_push(bool on) { g_finish_push = on; }
void guest_hits_set_hp_scale(float k) { g_hp_scale = coop_scaling::clamp_scale(k); }

void guest_hits_set_duel(bool on) {
    g_duel_on = on;
    std::lock_guard lock(g_mutex);
    g_duel_out.clear();
}

std::vector<int32_t> guest_hits_take_duel_blows() {
    std::deque<std::pair<uint64_t, int32_t>> blows;
    {
        std::lock_guard lock(g_mutex);
        blows.swap(g_duel_out);
    }
    std::vector<int32_t> out;
    if (blows.empty()) return out;
    const auto us = game::actor_world_position(capture_own_player_key());
    auto them = puppet_remote_position();  // while they ride, their copy stays behind
    if (!us || !them) return out;
    them->x += puppet_offset_m();
    for (const auto& [ms, base] : blows) {
        if (ms - g_duel_last_ms < 350) continue;
        const float dx = us->x - them->x, dz = us->z - them->z;
        if (std::fabs(us->y - them->y) >= 2.0f || dx * dx + dz * dz > kDuelReachM * kDuelReachM) continue;
        g_duel_last_ms = ms;
        out.push_back(base);
    }
    return out;
}

bool guest_hits_partner_blow_recent(uint32_t enemy) {
    std::lock_guard lock(g_partner_blow_mutex);
    const auto b = g_partner_blow.find(enemy);
    return b != g_partner_blow.end() && now_ms() - b->second < 3000;
}

bool guest_hits_finished(uint32_t enemy) {
    std::lock_guard lock(g_partner_blow_mutex);
    const auto f = g_finished.find(enemy);
    return f != g_finished.end() && now_ms() - f->second < kLandsMs;
}

void guest_hits_set_enabled(bool on, bool stagger) {
    g_enabled = on;
    g_stagger = stagger;
    log::info("Co-op: the other player's blows on our enemies' copies {} applied{}", on ? "are" : "are not",
              on && stagger ? " (with the stagger)" : "");
}

void guest_hits_set_collision(bool on) {
    g_collision = on;
    if (on) log::info("Co-op: our thrown or knocked hits on the copies are passed on ([coop] guest_hit_collision=1)");
}

void guest_hits_observe_c2s(const uint8_t* packet, size_t size) {
    // Learning runs even when we play alone; GuestHits only with [coop] guest_hits.
    if (size < 5) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    const uint8_t* p = packet + 5;
    const size_t n = size - 5;
    if (g_enabled) log_unsent(op, p, n);
    if (g_enabled && op == kOpAttackByCollisionReq) on_collision(p, n);
    if (op != kOpDoFrameEventReq || n < kFrameHead + kTargetEntry || p[0] != 0x04) return;
    const uint32_t own = capture_own_player_key();
    if (!own) return;
    if (u32_at(p + 1) != own) {
        if (g_enabled) log_other_blow(u32_at(p + 1), targets_of(p, n));
        return;
    }
    const uint64_t act = act_of(p + kFrameAccessor);
    const auto targets = targets_of(p, n);
    // 12-10: the entry size is read from the parser (685 on 3850, 720 on 3999), never seen in a capture: the
    // first blows of a session say whether the last entry really starts with an actor key.
    static std::atomic<int> s_shown{0};
    if (s_shown.fetch_add(1) < 5) {
        const uint32_t last = u32_at(p + n - kTargetEntry);
        log::info("Piece 4: our blow DoFrameEventReq {} B, entry {} B: last entry key 0x{:08X} ({}), {} target(s) found",
                  n, kTargetEntry, last, keys::is_actor_key(last) ? "an actor key" : "NOT an actor key", targets.size());
    }
    static std::atomic<int> s_copy_target{0};
    for (uint32_t t : targets) {
        if (t == kPuppetPlayer && s_copy_target.fetch_add(1) < 3) {
            log::info("Duel: the game lists the other player's copy as a target of our blow (attack {})", act_text(act));
        }
    }
    std::lock_guard lock(g_mutex);
    g_pending.push_back({act, targets, now_ms()});
    while (g_pending.size() > 32) g_pending.pop_front();
    if (g_duel_on.load(std::memory_order_relaxed) && g_duel_out.size() < 16) {
        double base = learnt_base_locked(act);
        if (base <= 0) base = seed_base(act);
        if (base > 0) {
            g_duel_out.emplace_back(now_ms(), static_cast<int32_t>(std::lround(std::min(base, kMaxHitHp) * 1000)));
        }
    }
    const int32_t basic = basic_base_x10(g_attacks) * 100;  // HP x1000, for an attack neither game knows
    for (uint32_t target : targets) {
        if (!g_enabled || !is_enemy_copy_key(target)) continue;
        // A copy of the other player's enemy: tell them. Our own base for this
        // attack if we learnt it (our gear), else 0 and they use theirs.
        const int32_t base = static_cast<int32_t>(std::lround(learnt_base_locked(act) * 1000));
        Bytes ev(kGuestHitSize);
        const uint32_t hash = static_cast<uint32_t>(act >> 32), frame = static_cast<uint32_t>(act);
        std::memcpy(ev.data(), &target, 4);
        std::memcpy(ev.data() + 4, &hash, 4);
        std::memcpy(ev.data() + 8, &frame, 4);
        const auto k = g_attacks.find(act);
        const bool staggers = k != g_attacks.end() && mostly_staggers(k->second.blows, k->second.staggers);
        ev[12] = static_cast<uint8_t>(p[kFrameAccessor] | (staggers ? kGuestStaggers : 0));
        std::memcpy(ev.data() + kGuestHitBase, &base, 4);
        std::memcpy(ev.data() + kGuestHitBasic, &basic, 4);
        if (g_out.size() < 64) g_out.push_back({proto::EventKind::GuestHit, std::move(ev)});
        if (g_sent_log++ < 300) {
            log::info("Piece 4: we hit the copy 0x{:08X} (attack {}, our base {})", target, act_text(act),
                      base ? std::format("{:.1f} hp", base / 1000.0) : std::string("not learnt"));
        }
    }
}

void guest_hits_observe_s2c(const uint8_t* packet, size_t size) {
    if (size < 5 + 8) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    if (op != kOpAttackTargetAck && op != kOpApplyActionRestrictionAck && op != kOpOnPostBuffDamagedAck &&
        op != kOpNotifyHandleFatalAck && op != kOpApplyBuffAck && op != kOpActorLoadDataAck) {
        return;
    }
    const uint8_t* p = packet + 5;
    const size_t n = size - 5;
    if (op == kOpActorLoadDataAck) {
        const auto head = enemy_load::read_head({p, n});
        if (!head || !is_real_enemy(head->key)) return;
        const auto origin = enemy_load::origin({p, n});
        std::lock_guard lock(g_mutex);
        if (g_origins.size() > 20000) g_origins.clear();  // no cheat kill for those then
        g_origins[head->key] = origin;
        return;
    }
    const uint32_t own = capture_own_player_key();
    if (!own) return;
    BossBlow boss_blow;
    std::unique_lock lock(g_mutex);
    switch (op) {
        case kOpAttackTargetAck: on_attack_target(p, n, own, boss_blow); break;
        case kOpApplyActionRestrictionAck: on_restriction(p, n, own); break;
        case kOpOnPostBuffDamagedAck:
            // Our own native blow on an enemy the other player is fighting: give part of it back.
            // Our injected VaryStatCheatReqs make no OnPostBuffDamagedAck (pieza4-capturas.md).
            if (g_enabled && coop_scaling::active(g_hp_scale) && n >= 0x10 && u32_at(p + 4) == own) {
                const uint32_t target = u32_at(p);
                const auto e = g_guest_engaged.find(target);
                // Not right after we injected the other player's blow on it: should that
                // blow ever come back as a damage receipt, it must not be scaled twice.
                const auto ch = g_cheated.find(target);
                const bool just_cheated = ch != g_cheated.end() && now_ms() - ch->second < 300;
                if (e != g_guest_engaged.end() && now_ms() - e->second < coop_scaling::kFightWindowMs &&
                    !just_cheated && g_give_back.size() < 64) {
                    g_give_back.push_back({target, u32_at(p + 0x0C) / 1000.0});
                }
            }
            on_damaged(p, n, own, boss_blow);
            break;
        case kOpNotifyHandleFatalAck:
            if (g_enabled) on_fatal(p, n);
            break;
        case kOpApplyBuffAck: on_buff(p, n); break;
    }
    lock.unlock();
    check_boss(boss_blow);
}

std::vector<proto::GameEvent> guest_hits_take_events() {
    for (const auto& ev : g_delayed.take(now_ms())) apply_hit(ev);
    std::deque<GiveBack> give;
    {
        std::lock_guard lock(g_mutex);
        give.swap(g_give_back);
    }
    for (const auto& g : give) {
        const int32_t back = coop_scaling::give_back(g.hp, g_hp_scale);
        if (back <= 0) continue;
        const auto st = capture_enemy_state(g.enemy);
        if (st.dead || st.hp <= 1000 || !enemy_hostile_in_combat(g.enemy)) continue;  // dying or done: leave it
        {
            std::lock_guard lock(g_mutex);
            if (g_finishing.count(g.enemy)) continue;
        }
        const bool ok = vary_hp(g.enemy, back);
        if (g_give_back_log++ < 20) {
            log::info("Piece 4: co-op toughness x{:.2f}: our blow of {:.1f} hp on 0x{:08X}, {} hp given back{}",
                      g_hp_scale.load(), g.hp, g.enemy, back, ok ? "" : " (NOT sent)");
        }
    }
    finish_survivors();
    std::lock_guard lock(g_mutex);
    std::vector<proto::GameEvent> out(std::make_move_iterator(g_out.begin()), std::make_move_iterator(g_out.end()));
    g_out.clear();
    return out;
}

void apply_hit(const proto::GameEvent& ev) {
    if (!g_enabled || ev.kind != proto::EventKind::GuestHit || ev.payload.size() != kGuestHitSize) return;
    const uint8_t* e = ev.payload.data();
    const uint32_t copy = u32_at(e), hash = u32_at(e + 4), frame = u32_at(e + 8);
    const uint8_t type = e[12] & 0x7F;
    const bool their_staggers = (e[12] & kGuestStaggers) != 0;  // their game knows, ours may not yet
    int32_t their_base = 0, their_basic = 0;
    std::memcpy(&their_base, e + kGuestHitBase, 4);
    std::memcpy(&their_basic, e + kGuestHitBasic, 4);
    // Arrows (type 1) come as ProjectileInfo key + a << 8 | b, like act_of().
    const uint64_t act = act_key(hash, frame);
    const uint32_t enemy = enemy_original_of(copy);
    if (!enemy) {
        if (g_applied++ < 50) log::info("Piece 4: the other player hit copy 0x{:08X}, which is not ours (any more)", copy);
        return;
    }
    const auto state = capture_enemy_state(enemy);
    if (state.dead || state.hp == 0) return;  // a corpse (or a stunned enemy about to die)
    const uint32_t variant = enemy_variant(enemy);
    const bool boss = enemy_load::is_excluded_variant(variant);
    // Only a hostile enemy that is fighting, with their copy by it, at a
    // plausible rate (H6): never townsfolk, allies or quest NPCs we copied.
    const char* refused = nullptr;
    const uint64_t now = now_ms();
    float distance = -1.0f;
    std::optional<proto::Vec3> at, from;  // the enemy and their player: never our own
    if (puppet_local_paused()) {
        // Our game is paused (the respawn menu after we died): our client and
        // server stand still, a queued blow would only wait and be dropped.
        refused = "our game is paused";
    } else if (const char* why = boss ? boss_refuses(enemy, state.hp, now) : nullptr) {
        refused = why;
    } else if (!enemy_guest_may_hit(enemy)) {
        refused = "it is not fighting either of us (nor a zone enemy we copied)";
    } else {
        at = game::actor_world_position(enemy);
        from = puppet_remote_position();  // while they ride, their copy stays behind
        if (!from) from = game::actor_world_position(kPuppetPlayer);
        if (at && from) {
            const float dx = at->x - from->x, dy = at->y - from->y, dz = at->z - from->z;
            distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        }
        if (distance < 0) {
            refused = "their copy or the enemy is not here";
        } else if (distance > (type == 1 ? kMaxArrowDistance : kMaxMeleeDistance) + 2.0f * std::fabs(puppet_offset_m())) {
            refused = "their copy is too far from it";
        } else if (auto l = g_last_hit.find(enemy);
                   l != g_last_hit.end() && now - l->second < kMinHitGapMs && g_last_act[enemy] == act) {
            // The same attack frame again within 50 ms: a repeat. Another frame
            // or attack is another blow (7 Oct night: 6 of 21 real blows refused).
            refused = "too soon after their last blow on it";
        } else if (!g_hit_rate.take(now)) {
            refused = "too many blows";
        }
    }
    if (refused) {
        static std::map<std::string, uint32_t> s_reasons;  // each reason shows, however many of another came first
        if (g_refused_log++ < 20 || g_refused_log % 100 == 0 || s_reasons[refused]++ < 3) {
            log::info("Piece 4: the other player's blow on our enemy 0x{:08X} (copy 0x{:08X}, {:.1f} m) refused: {} "
                      "[{} refused]",
                      enemy, copy, distance, refused, g_refused_log);
        }
        return;
    }
    g_last_hit[enemy] = now;
    g_last_act[enemy] = act;
    std::optional<proto::Quat> rot;
    // [coop] finish_push: our game's answer to this attack of theirs, the latest clean one first (the latest of all may
    // be a blocked blow, with the guard's knock). Empty: we never used it.
    Bytes blow;
    if (!boss) {
        rot = game::actor_world_rotation(enemy);
        const bool spawned = puppet_spawned();
        std::lock_guard lock(g_mutex);
        if (g_aims.size() > 256) std::erase_if(g_aims, [&](const auto& a) { return now - a.second.ms >= kAimMs; });
        GuestAim& a = g_aims[enemy];
        if (const auto k = g_finish_push ? g_attacks.find(act) : g_attacks.end(); k != g_attacks.end()) {
            blow = k->second.kept_ata.empty() ? k->second.ata : k->second.kept_ata;
        }
        a = {*from, *at, rot, now, a.finisher_ms, spawned, blow};  // a finisher still unanswered keeps its time
    }
    // Never a boss: when it turns away from our own player its encounter ends (pendiente-jefes.md §2.6).
    if (!boss) {
        enemy_note_guest_blow(enemy);  // fighting us now: the guest started it
        aggro_request_target_on_copy(enemy);  // and it turns on the one who hit it
    }
    if (g_last_hit.size() > 256) {
        std::erase_if(g_last_hit, [&](const auto& h) { return now - h.second >= kMinHitGapMs; });
        std::erase_if(g_last_act, [&](const auto& h) { return !g_last_hit.count(h.first); });
    }

    // How much: their base for this attack (their gear) if they know it, else
    // ours (learnt, then measured seeds), else their basic attack's (guest_base),
    // times this enemy's defence. Attacks whose result is always "no damage" do none.
    GuestBase base{};
    double factor = 1;
    bool no_damage = false;
    Bytes ata, aar, buff;
    bool old_ata = false, old_stagger = false;  // the template is from CrimsonTogether_learnt.txt, not from this session
    uint64_t server_ms = 0;
    {
        std::lock_guard lock(g_mutex);
        factor = factor_locked(variant);
        auto a = g_attacks.find(act);
        // This session's batch of that attack, else the one kept from an earlier session.
        const auto take_stagger = [&](const Attack& x) {
            old_stagger = x.aar.empty();
            aar = old_stagger ? x.kept_aar : x.aar;
            buff = old_stagger ? x.kept_buff : x.buff;
        };
        // Stagger only for attacks that (nearly) always stagger.
        const bool known_stagger = a != g_attacks.end() && mostly_staggers(a->second.blows, a->second.staggers);
        if (a != g_attacks.end()) {
            no_damage = a->second.no_damage >= 2 && a->second.clean == 0;
            ata = a->second.ata;
            if (known_stagger) take_stagger(a->second);
        }
        // Its own batch never seen (counted only),
        // or not enough of our own blows with that attack to know (then the
        // measured table or their game decides): the latest staggering batch of any attack.
        if (aar.empty() && (known_stagger || ((a == g_attacks.end() || a->second.blows < 5) &&
                                              (seed_staggers(act) || their_staggers)))) {
            if (auto l = g_attacks.find(g_last_stagger_act); l != g_attacks.end()) take_stagger(l->second);
        }
        if (ata.empty() && a != g_attacks.end()) {
            ata = a->second.kept_ata;
            old_ata = !ata.empty();
        }
        if (ata.empty()) {
            // An attack of theirs we never used: any of our templates (only the AI event matters).
            for (const auto& [k, v] : g_attacks) {
                // Not the thrown finishing hit: that is no flinch.
                if (!v.ata.empty() && k != act_key(kCollisionProjectile, 0)) {
                    ata = v.ata;
                    break;
                }
            }
        }
        if (ata.empty()) {  // nothing hit yet in this session: any attack's kept one
            for (const auto& [k, v] : g_attacks) {
                if (v.kept_ata.empty()) continue;
                ata = v.kept_ata;
                old_ata = true;
                break;
            }
        }
        if (g_server_ms) server_ms = g_server_ms + (now_ms() - g_server_ms_at);
        base = guest_base(their_base, learnt_base_locked(act), seed_base(act), their_basic, kMaxHitHp, kDefaultBase);
    }
    int32_t damage = coop_scaling::guest_damage(
        no_damage ? 0 : std::max(1, static_cast<int32_t>(std::lround(std::min(base.hp * factor, kMaxHitHp)))),
        g_hp_scale);
    {
        std::lock_guard lock(g_partner_blow_mutex);
        g_partner_blow[enemy] = now;
        if (g_partner_blow.size() > 256) std::erase_if(g_partner_blow, [&](const auto& b) { return now - b.second > 5000; });
    }
    {
        std::lock_guard lock(g_mutex);
        if (boss) {
            // Not in g_guest_engaged: HP given back to a boss could lift it over a phase it already
            // left and play it twice. Its toughness is only that their blows are divided.
            damage = g_bosses[enemy].take(damage, state.hp, now);
        } else {
            g_guest_engaged[enemy] = now;
        }
        if (g_guest_engaged.size() > 256) {
            std::erase_if(g_guest_engaged,
                          [&](const auto& g) { return now - g.second >= coop_scaling::kFightWindowMs; });
        }
    }
    const bool lethal = !boss && damage > 0 && state.hp > 0 && static_cast<int64_t>(damage) * 1000 >= state.hp;

    bool ok = true;
    if (lethal) {
        bool pending;  // one finishing hit per death: finish_survivors sends a second, if it does not die of it
        {
            std::lock_guard lock(g_mutex);
            pending = !g_finishing.try_emplace(enemy, Finishing{now_ms(), 1}).second;
        }
        if (!pending) ok = finish_natively(enemy, state.hp, g_finish_arrow);
    } else if (damage > 0) {
        ok = vary_hp(enemy, -damage);
        if (!boss) {  // no "fatal" finish for a boss (on_fatal)
            std::lock_guard lock(g_mutex);
            g_cheated[enemy] = now_ms();
            if (g_cheated.size() > 256) g_cheated.erase(g_cheated.begin());
        }
    }

    // The blow as our client sees it, from the other player's copy. A staggering
    // blow is the restriction plus the hit buff (CC_Push...) with the same
    // instance id (pieza4-tambaleo.md §5.1), in one batch, and WITHOUT its
    // AttackTargetAck: an AttackTargetAck from a real actor (the copy, or even
    // our own player replaying an untouched real batch) sends the enemy
    // straight to the end of the reaction, while the restriction and the buff
    // alone, with the copy as their source, stagger it or knock it down (live
    // tests R1b-R1f, pieza4-tambaleo.md §8-9). The buff also tells the AI who
    // hit it. Other blows get the AttackTargetAck (push and AI event), placed and
    // turned to this blow. A lethal blow gets neither: the finishing hit's own
    // AttackTargetAck is its reaction (guest_hits_aim_s2c), one reaction for one death.
    // The stagger needs only the restriction and the buff; the plain reaction
    // needs the AttackTargetAck (none learnt until our own player hit an
    // enemy: 7 Oct night, 0 in the whole session, analisis-ia2/P2 §4.1).
    // A boss gets neither: both tell its AI who hit it (it could turn on the
    // copy), and its phases do not expect the stagger (pendiente-jefes.md §0.4).
    const bool copy_here = puppet_spawned();
    const bool can_stagger = g_stagger && !lethal && aar.size() == kAarSize && buff.size() == kBuffSize;
    bool staggered = false;
    const char* reaction = "";
    if (boss) {
        reaction = damage || no_damage ? " [a boss: only its HP]" : " [a boss: its last HP is for our own player]";
    } else if (copy_here && !lethal && (can_stagger || ata.size() >= 0x30)) {
        std::vector<std::pair<uint16_t, Bytes>> batch;
        if (can_stagger) {
            const uint32_t instance = 0x8000F000u + (g_next_instance++ & 0xFFF);
            retarget(aar, buff, enemy, kPuppetPlayer, instance, from, server_ms);
            batch.emplace_back(kOpApplyActionRestrictionAck, std::move(aar));
            batch.emplace_back(kOpApplyBuffAck, std::move(buff));
            staggered = true;
        } else {
            // A borrowed answer (an attack we never used: `blow` is empty) comes with that other attack's knock.
            if (g_finish_push) soften_knock(ata, blow);
            place_hit(ata, *at);
            aim(ata, *from, *at, rot);  // refused: sent as learnt
            std::memcpy(ata.data(), &enemy, 4);
            std::memcpy(ata.data() + 4, &kPuppetPlayer, 4);
            batch.emplace_back(kOpAttackTargetAck, std::move(ata));
        }
        puppet_inject_s2c_batch(batch);
        if (can_stagger ? old_stagger : old_ata) reaction = " (as learnt in an earlier session)";
    } else if (copy_here && !lethal) {
        reaction = " [no reaction learnt yet for that attack: hit an enemy yourself once]";
        ++g_no_reaction;
    }
    static uint32_t s_boss_log = 0;  // apart: a boss comes long after the first 300 blows
    if (g_applied++ < 300 || (boss ? s_boss_log++ < 100 : g_no_reaction % 50 == 1 && *reaction)) {
        log::info("Piece 4: the other player hit our enemy 0x{:08X} (type {}, hp {}) with {}: {}{}{}", enemy, variant,
                  state.hp >= 0 ? std::format("{:.0f}", state.hp / 1000.0) : std::string("?"), act_text(act),
                  no_damage ? std::string("no damage (that attack never hurts)")
                            : std::format("-{} hp ({} base {:.1f} x defence {:.3f}){}", damage, base.source, base.hp,
                                          factor,
                                          lethal ? ", lethal" : ""),
                  ok ? "" : " (NOT sent)",
                  !copy_here ? " [their copy is not here: no reaction]"
                             : std::format("{}{}", staggered ? " + stagger" : "", reaction));
    }
}

void guest_hits_on_event(const proto::GameEvent& ev, uint64_t delay_ms) {
    if (!g_enabled || ev.kind != proto::EventKind::GuestHit) return;
    g_delayed.add(now_ms() + delay_ms, ev);
}

}  // namespace cdmp::net
