#include "mod/net/boss_share.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <utility>

#include "common/boss_guard.h"
#include "common/boss_state.h"
#include "common/enemy_load.h"
#include "common/enemy_twin.h"
#include "common/keys.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/guest_hits.h"
#include "mod/net/local_capture.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/share_state.h"
#include "mod/net/troc_sniffer.h"
#include "mod/render/hud.h"

namespace cdmp::net {
namespace {

namespace off = game::build_4090;

constexpr uint16_t kOpVaryHPAck = 2352;             // +0 actor | +4 stat | +8 u64 HP | +0x18 u64 max | +0x54 source
constexpr uint16_t kOpOnPostBuffDamagedAck = 2517;  // +0 target | +4 attacker | +0x0C u64 damage x1000
constexpr uint16_t kOpAttackTargetAck = 2692;       // +0 target | +4 attacker
constexpr uint16_t kOpNotifyHandleDeadAck = 2664;   // +0 dead
constexpr uint16_t kOpSetAvoidByCutSceneAck = 2648;  // u8 4 | u32 user | u64 stage | u8 1 start, 0 end
constexpr uint16_t kOpStageBranchStateAck = 2602;   // u8 4 | u32 user | u64 stage | u32 new state
constexpr uint16_t kOpDeleteSequencerAck = 3096;    // u32 user | u64 stage | u32 StageInfo key | u8 reason
constexpr uint16_t kOpPrepareSequencerAck = 2379;   // +9 u64 stage | +0x13 u32 StageInfo key | +0x1B u32 name hash
constexpr uint16_t kOpVaryStatCheatReq = 2657;      // u32 key | u32 stat | u8 mode | i32 delta | u8 | u8
constexpr uint32_t kStatHP = 0x000F4240;
constexpr uint8_t kRemovedLoading = 19, kRemovedFar = 25;
constexpr uint64_t kNoticeAfterMs = 5000;  // a boss both of us have shows in one game first

std::mutex g_mutex;
boss::Fights g_fights{static_cast<uint32_t>(GetTickCount64()) ^ GetCurrentProcessId() * 2654435761u};
std::atomic<bool> g_story_bosses{true};  // [coop] share_bosses
// boss_fight_here() and boss_cutscene(): the game's own threads ask, every frame, and must not wait for us.
std::atomic<uint64_t> g_fight_until{0}, g_cut_until{0};

// Network thread.
bool g_garbage_told = false;
std::vector<boss::Bar> g_shown;
uint64_t g_unseen_since = 0;

template <class T>
T read(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

std::string boss_name(std::span<const uint8_t> load) {
    std::string name = enemy_load::name(load);
    if (name.find_first_not_of("? ") == std::string::npos) name.clear();  // in a language we cannot send
    return name;
}

// g_mutex held. Our own boss's load. Only one that a stage placed is shared as a boss. What else carries a boss's
// character (the open world's uniques, a twin of ours) is shared as an enemy, or else is kept (Fights::on_kept) and,
// if a sequence placed it, shared as well (Fights::on_found).
void on_load(std::span<const uint8_t> load, uint64_t now) {
    const auto head = enemy_load::read_head(load);
    if (!head || head->owner || !keys::is_game_world_key(head->key) || !enemy_load::is_excluded_variant(head->variant)) return;
    if (const auto stage = boss::stage_of(load)) {
        g_fights.on_load(head->key, stage->hash, head->variant, stage->id, boss_name(load), now);
        return;
    }
    // A camp member is its camp's business (native_suppress.cpp holds it with its leader).
    const auto tail = enemy_load::parse_tail(load);
    const bool kept = !(tail && tail->parent) && !enemy_twin::own_spawn(load);
    // Only a kept one: any other may be hidden for the host's copy, which must then not wait for it.
    const auto found = kept && g_story_bosses ? boss::found_stage(load) : std::nullopt;
    if (found) g_fights.on_found(head->key, found->hash, head->variant, found->id, boss_name(load), now);
    if (kept) g_fights.on_kept(head->key, head->variant);
    static std::set<uint32_t> told;
    if (told.size() < 64 && told.insert(head->variant).second) {
        const auto origin = enemy_load::origin(load);
        const auto at = enemy_load::origin_at(load);
        log::info("Boss: {} (character {}, 0x{:08X}): origin '{}' 0x{:08X}/{} (stage field {} B after T0), faction {}, "
                  "type {}, {} B; {}; {}",
                  enemy_load::name(load), head->variant, head->key, static_cast<char>(origin.kind), origin.id, origin.sub,
                  at && at->stage ? at->stage - at->t0 : 0, head->faction, head->type, load.size(),
                  found ? "shared with the other player's once our game runs that sequence" : "not shared as a boss",
                  kept ? "ours stays and a copy of the host's waits" : "a copy of the host's may stand in for ours");
    }
}

// g_mutex held. `own`: our player's key, 0 if not known yet.
void observe(uint16_t op, const uint8_t* p, size_t n, uint32_t own) {
    const uint64_t now = GetTickCount64();
    switch (op) {
        case off::kOpActorLoadDataAck: return on_load({p, n}, now);
        case off::kOpRemoveActorAck:
            if (n < 10) return;
            for (size_t i = 6; i + 4 <= n; i += 4) {
                g_fights.on_removed(read<uint32_t>(p + i), now, p[5] == kRemovedLoading || p[5] == kRemovedFar);
            }
            return;
        case kOpVaryHPAck: {
            if (n != 92 || read<uint32_t>(p + 4) != kStatHP) return;
            const uint32_t key = read<uint32_t>(p);
            const int64_t hp = read<int64_t>(p + 8);
            if (own && key == own && hp > 0) g_fights.on_own_up();
            return g_fights.on_hp(key, hp, read<int64_t>(p + 0x18), own && read<uint32_t>(p + 0x54) == own, now);
        }
        case kOpOnPostBuffDamagedAck:
            if (n >= 0x14 && own && read<uint32_t>(p + 4) == own) {
                g_fights.on_receipt(read<uint32_t>(p), read<int64_t>(p + 0x0C), now);
            }
            return;
        case kOpAttackTargetAck:
            if (n >= 8 && own && read<uint32_t>(p) == own) g_fights.on_struck_us(read<uint32_t>(p + 4), now);
            return;
        case kOpNotifyHandleDeadAck: {
            if (n != 19) return;
            const uint32_t key = read<uint32_t>(p);
            if (!own || key != own) return g_fights.on_dead(key, now);
            return g_fights.on_own_death();
        }
        case kOpSetAvoidByCutSceneAck:
            if (n >= 14 && p[0] == 4 && p[13] <= 1) g_fights.on_cutscene(read<uint64_t>(p + 5), p[13] == 1, now);
            return;
        case kOpStageBranchStateAck:
            if (n >= 17 && p[0] == 4) g_fights.on_stage_step(read<uint64_t>(p + 5), now);
            return;
        case kOpDeleteSequencerAck: return g_fights.on_sequence_deleted({p, n}, now);
        case kOpPrepareSequencerAck:
            if (n >= 0x1F) g_fights.on_sequence(read<uint32_t>(p + 0x1B), now);
            return;
        default: return;
    }
}

bool take_hp(uint32_t key, int32_t hp) {
    std::vector<uint8_t> packet(5 + 15);
    const uint16_t size = 15;
    const int32_t delta = -hp;
    std::memcpy(packet.data(), &kOpVaryStatCheatReq, 2);
    std::memcpy(packet.data() + 3, &size, 2);
    std::memcpy(packet.data() + 5, &key, 4);
    std::memcpy(packet.data() + 9, &kStatHP, 4);
    std::memcpy(packet.data() + 14, &delta, 4);
    return sniffer_inject_c2s(std::move(packet));
}

// The other player's bosses that we do not have. The guest sees a copy: a bar. The host sees nothing.
void show(std::vector<boss::Bar> bars) {
    const bool host = story_role() == StoryRole::Host;
    const uint64_t now = GetTickCount64();
    if (!host || bars.empty()) {
        g_unseen_since = 0;
        render::hud_notice(render::NoticeSlot::Boss, "", false);
    } else if (!g_unseen_since) {
        g_unseen_since = now;
    } else if (now - g_unseen_since >= kNoticeAfterMs) {
        const std::string& name = bars.front().name;
        render::hud_notice(render::NoticeSlot::Boss,
                           std::format("The other player is fighting {} of their own story: you cannot see it",
                                       name.empty() ? "a boss" : name + ", a boss"),
                           false, 15000);
    }
    if (host) bars.clear();
    if (bars == g_shown) return;
    g_shown = bars;
    render::hud_set_bosses(std::move(bars));
}

}  // namespace

void boss_set_hp_scale(float k) {
    std::lock_guard lock(g_mutex);
    g_fights.set_scale(k);
}

void boss_set_story_bosses(bool on) { g_story_bosses = on; }
bool boss_story_bosses() { return g_story_bosses; }

const char* boss_protected(uint32_t key) {
    static const auto exe = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const char* why = boss::protection(game::safe_read, exe, key);
    static std::mutex mutex;
    static std::map<uint32_t, const char*> told;
    static int lines = 0;
    std::lock_guard lock(mutex);
    const auto [last, first] = told.try_emplace(key, why);
    if ((first || std::exchange(last->second, why) != why) && lines < 300) {
        ++lines;
        log::info("Boss: 0x{:08X}: what the game's own state says of damage on it: {}", key, why ? why : "open");
    }
    return why;
}

void boss_observe_s2c(const uint8_t* packet, size_t size) {
    if (size < 5) return;
    static bool was_loading = false;
    const bool loading = sniffer_world_loading(), began = loading && !was_loading;
    was_loading = loading;
    const uint16_t op = read<uint16_t>(packet);
    switch (op) {  // the rest (hundreds a second) without a lock
        case off::kOpActorLoadDataAck:
        case off::kOpRemoveActorAck:
        case kOpVaryHPAck:
        case kOpOnPostBuffDamagedAck:
        case kOpAttackTargetAck:
        case kOpNotifyHandleDeadAck:
        case kOpSetAvoidByCutSceneAck:
        case kOpStageBranchStateAck:
        case kOpDeleteSequencerAck:
        case kOpPrepareSequencerAck: break;
        default:
            if (!began) return;
    }
    const uint32_t own = capture_own_player_key();
    std::vector<std::string> notes;
    {
        std::lock_guard lock(g_mutex);
        if (began) g_fights.on_world_loading();
        observe(op, packet + 5, size - 5, own);
        g_fight_until = g_fights.fight_until(), g_cut_until = g_fights.cutscene_until();
        notes = g_fights.take_notes();
    }
    for (const auto& note : notes) log::info("Boss: {}", note);
}

void boss_tick(bool in_world, uint32_t) {
    std::vector<boss::Order> orders;
    std::vector<boss::Bar> bars;
    std::vector<std::string> notes;
    const bool ready = in_world && !sniffer_world_loading() && !puppet_local_paused();
    {
        std::lock_guard lock(g_mutex);
        const uint64_t now = GetTickCount64();
        orders = g_fights.step(ready, now);
        g_fight_until = g_fights.fight_until(), g_cut_until = g_fights.cutscene_until();
        bars = g_fights.bars(now);
        notes = g_fights.take_notes();
    }
    for (const auto& note : notes) log::info("Boss: {}", note);
    for (const auto& o : orders) {
        // Held while the game's own state keeps damage off it: the request that takes the HP does not ask.
        const bool held = g_story_bosses && boss_protected(o.key);
        if (!held && (o.hp ? take_hp(o.key, o.hp) : guest_hits_finish(o.key))) continue;
        std::lock_guard lock(g_mutex);
        g_fights.order_refused(o);
    }
    show(std::move(bars));
}

std::optional<std::vector<uint8_t>> boss_take_outgoing() {
    std::lock_guard lock(g_mutex);
    return g_fights.take_message(GetTickCount64());
}

void boss_on_message(const std::vector<uint8_t>& bytes, uint32_t) {
    auto reports = boss::decode(bytes);
    if (!reports) {
        if (!std::exchange(g_garbage_told, true)) log::warn("Boss: a message of {} bytes made no sense: ignored", bytes.size());
        return;
    }
    std::lock_guard lock(g_mutex);
    g_fights.on_message(std::move(*reports), GetTickCount64());
}

void boss_reset() {
    {
        std::lock_guard lock(g_mutex);
        g_fights.on_link_lost();
    }
    g_garbage_told = false;
    show({});
}

bool boss_cutscene() { return GetTickCount64() < g_cut_until; }

bool boss_own_here(uint32_t variant) {
    std::lock_guard lock(g_mutex);
    return g_fights.own_here(variant, GetTickCount64());
}

bool boss_fight_here() { return GetTickCount64() < g_fight_until; }

}  // namespace cdmp::net
