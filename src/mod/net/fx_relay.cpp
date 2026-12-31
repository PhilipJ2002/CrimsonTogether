#include "mod/net/fx_relay.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <utility>

#include <safetyhook.hpp>

#include "common/fx_shot.h"
#include "common/fx_state.h"
#include "mod/game/actor_lookup.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/enemy_relay.h"
#include "mod/net/local_capture.h"
#include "mod/net/remote_puppet.h"

namespace cdmp::net {
namespace {

constexpr uint32_t kPuppetPlayer = 0xA010F001;
constexpr uint16_t kOpFailedToCreateProjectileReq = 2117, kOpOnHitProjectileReq = 2290;
constexpr uint32_t kShotsPerS = 40;  // a volley is about ten

constexpr uint32_t kStatesPerS = 20;
constexpr uint16_t kOpCatchActionResultAck = 2389;

// Of the other player, shown here; the network thread only. By their number: only what was shown is taken away.
fx::ShownShots g_shots, g_buffs;

// The game takes a buff away without asking whether there is a buff component (exe+0xDF88A0).
bool copy_has_buff_component() {
    const auto copy = game::find_actor(kPuppetPlayer);
    const auto comps = copy ? game::read_ptr(*copy + game::build_4090::kActor_ComponentTable) : std::nullopt;
    return comps && game::read_ptr(*comps + 0xF0);
}

bool is_shot_op(uint16_t op) { return op == fx::kOpCreateProjectile || op == fx::kOpRemoveProjectile; }

std::vector<uint8_t> relay_event(uint16_t op, std::span<const uint8_t> body) {
    std::vector<uint8_t> event(2);
    std::memcpy(event.data(), &op, 2);
    event.insert(event.end(), body.begin(), body.end());
    return event;
}

// Where a rope is hooked, in the world: bool (rope component, i8 slot, transform* out), +0x1C of it the point. The
// game asks for it every frame while the rope is out; the message has it relative to a thing only this PC knows.
constexpr uintptr_t kRopeTarget = 0x6DA840;
constexpr uint8_t kRopeTargetHead[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41,
                                       0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0x70, 0xFF,
                                       0xFF, 0xFF, 0x48, 0x81, 0xEC, 0x90, 0x01, 0x00, 0x00};
SafetyHookInline g_rope_target;
std::atomic<bool> g_want_place{false};  // our rope's message waits for its place
std::mutex g_place_mutex;
std::optional<proto::Vec3> g_place;

bool __fastcall rope_target(uintptr_t comp, int slot, void* out) {
    const bool ok = g_rope_target.call<bool>(comp, slot, out);
    if (!ok || !g_want_place.load(std::memory_order_relaxed) || (slot & 0xFF) != 0) return ok;
    const auto actor = game::read_ptr(comp + 8);
    const auto key = actor ? game::read<uint32_t>(*actor + game::build_4090::kActor_Key) : std::nullopt;
    if (!key || *key != capture_own_player_key()) return ok;
    if (const auto p = game::read<proto::Vec3>(reinterpret_cast<uintptr_t>(out) + 0x1C)) {
        std::lock_guard lock(g_place_mutex);
        g_place = *p;
        g_want_place = false;
    }
    return ok;
}

// Sniffer writer thread. Our own rope on a rock, a wall or an actor goes out a second time, with the place the game
// found for it: the message alone says nothing to the other PC, which leaves it out.
std::optional<std::vector<uint8_t>> own_rope(uint16_t op, std::span<const uint8_t> body, uint32_t own) {
    static std::vector<uint8_t> waiting;
    static uint64_t since = 0;
    static int logged = 0;
    const uint64_t now = GetTickCount64();
    if (op == game::build_4090::kOpRemoteCatchResultAck && body.size() == fx::kRopeSize &&
        fx::get<uint32_t>(body, 0) == own) {
        const bool wait = g_rope_target && fx::rope_needs_place(body);
        if (logged++ < 30) {
            log::info("Rope: ours, slot {} type {} on class {} actor 0x{:08X}, point ({:.1f}, {:.1f}, {:.1f}){}",
                      body[fx::kRopeSlot], body[fx::kRopeType], body[fx::kRopeClass],
                      fx::get<uint32_t>(body, fx::kRopeActor), fx::get<float>(body, fx::kRopePoint),
                      fx::get<float>(body, fx::kRopePoint + 4), fx::get<float>(body, fx::kRopePoint + 8),
                      wait ? ": its place in the world follows" : "");
        }
        waiting.clear();
        if (wait) waiting.assign(body.begin(), body.end()), since = now;
        {
            std::lock_guard lock(g_place_mutex);
            g_place.reset();
            g_want_place = wait;
        }
        return std::nullopt;
    }
    if (waiting.empty()) return std::nullopt;
    std::optional<proto::Vec3> p;
    {
        std::lock_guard lock(g_place_mutex);
        p = g_place;
    }
    if (!p && now - since < 2000) return std::nullopt;
    g_want_place = false;
    const auto body_out = std::exchange(waiting, {});
    const auto me = game::actor_world_position(own);
    // A place far from us is not one: the reading is wrong, the other player sees no rope as before.
    const float far_m = p && me ? std::hypot(p->x - me->x, p->y - me->y, p->z - me->z) : INFINITY;
    const bool good = far_m <= 100.0f;
    if (logged < 60) {
        ++logged;
        log::info("Rope: its place {}, {:.1f} m from us, after {} ms: {}",
                  p ? std::format("({:.1f}, {:.1f}, {:.1f})", p->x, p->y, p->z) : std::string("was not found"), far_m,
                  now - since, good ? "sent to the other player" : "left out");
    }
    if (!good) return std::nullopt;
    const float world[3] = {p->x, p->y, p->z};
    return relay_event(game::build_4090::kOpRemoteCatchResultAck, fx::rope_at(body_out, world));
}

}  // namespace

void fx_install() {
    if (g_rope_target) return;
    const auto fn = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + kRopeTarget;
    uint8_t head[sizeof kRopeTargetHead];
    if (game::safe_read(fn, head, sizeof head) && std::memcmp(head, kRopeTargetHead, sizeof head) == 0) {
        g_rope_target = safetyhook::create_inline(reinterpret_cast<void*>(fn), reinterpret_cast<void*>(rope_target));
    }
    log::info("Rope: the hook for its place {}", g_rope_target ? "installed" : "NOT installed: only trees are shown");
}

std::optional<std::vector<uint8_t>> fx_observe_s2c(const uint8_t* packet, size_t size) {
    if (size < 5 + 4) return std::nullopt;
    uint16_t op = 0;
    std::memcpy(&op, packet, 2);
    const std::span<const uint8_t> body(packet + 5, size - 5);
    const uint32_t own = capture_own_player_key();
    if (!own) return std::nullopt;
    // The rope's place goes out with a message of somebody else: ours may have to be sent itself.
    if (op == game::build_4090::kOpRemoteCatchResultAck || fx::get<uint32_t>(body, 0) != own) {
        return own_rope(op, body, own);
    }
    if (op == fx::kOpElement) {
        static fx::PerSecond states(kStatesPerS);
        const auto b = fx::clean_element(body, own, kPuppetPlayer);
        if (!b || !states.take(GetTickCount64())) return std::nullopt;
        static int told = 0;
        if (told++ < 30) {
            log::info("Effects: ours, element 0x{:08X} from state {} to {}, sent", fx::get<uint32_t>(*b, 4),
                      (*b)[fx::kElementBefore], (*b)[fx::kElementNow]);
        }
        return relay_event(op, *b);
    }
    if (op == kOpCatchActionResultAck && body.size() >= 8) {
        // Not shown to the other player yet: what we hold has another key there, or is not there at all.
        static int told = 0;
        const uint32_t held = fx::get<uint32_t>(body, 4);
        if (told++ < 20) {
            log::info("Grab: we hold 0x{:08X} ({} B), {}", held, body.size(),
                      keys::is_mod_key(held)  ? "a copy of the host's"
                      : enemy_copy_of(held)   ? "the other player has a copy of it"
                                              : "only in our world");
        }
        return std::nullopt;
    }
    if (!is_shot_op(op)) return std::nullopt;
    // Not sent and not logged as an unknown shot: these took many of the few lines below.
    if (op == fx::kOpCreateProjectile && fx::is_collision(body)) return std::nullopt;
    static fx::PerSecond rate(kShotsPerS);  // this thread only
    auto b = fx::clean_shot(op, body, own, kPuppetPlayer);
    const bool send = b && rate.take(GetTickCount64());
    static int logged = 0;
    if (op == fx::kOpCreateProjectile && body.size() > fx::kShotShape && logged < 20) {
        ++logged;
        log::info("Shots: ours, {} B, what 0x{:08X} / 0x{:08X}, shape {}, number {}: {}", body.size(),
                  fx::get<uint32_t>(body, 0x6E), fx::get<uint32_t>(body, fx::kShotInfo), body[fx::kShotShape],
                  fx::get<uint32_t>(body, fx::kShotIndex),
                  send ? "sent to the other player" : b ? "too many in a second, left out" : "not a form we know, left out");
    }
    if (!send) return std::nullopt;
    return relay_event(op, *b);
}

void fx_observe_c2s(const uint8_t* packet, size_t size) {
    if (size < 5 + 12) return;
    uint16_t op = 0;
    std::memcpy(&op, packet, 2);
    if (op != kOpFailedToCreateProjectileReq && op != kOpOnHitProjectileReq) return;
    uint32_t w[3];
    std::memcpy(w, packet + 5, sizeof w);
    if (w[0] != kPuppetPlayer && w[1] != kPuppetPlayer && w[2] != kPuppetPlayer) return;
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 20) {
        log::info("Shots: our game says a shot of the other player's copy {} ({:08X} {:08X} {:08X})",
                  op == kOpOnHitProjectileReq ? "hit something" : "could not be made", w[0], w[1], w[2]);
    }
}

// Network thread: a buff or an elemental state of the other player, for their copy.
static void show_state(uint16_t op, std::span<const uint8_t> body, int64_t ts_shift_ms, uint64_t delay_ms) {
    static fx::PerSecond rate(kStatesPerS * 2);
    static uint32_t shown = 0, left_out = 0;
    const uint64_t clock = capture_game_clock_ms();
    const auto b = op == fx::kOpElement ? fx::clean_element(body, kPuppetPlayer, kPuppetPlayer)
                                        : fx::clean_buff(body, kPuppetPlayer, ts_shift_ms, clock + delay_ms);
    bool ok = b && clock;
    if (ok && op != fx::kOpElement) ok = copy_has_buff_component();
    if (ok && op == fx::kOpUnapplyBuff) {
        if (!g_buffs.remove(fx::get<uint32_t>(*b, fx::kBuffNumber))) return;
    } else if (ok) {
        ok = rate.take(GetTickCount64());
        if (ok && op == fx::kOpApplyBuff) g_buffs.add(fx::get<uint32_t>(*b, fx::kBuffNumber));
    }
    if (!ok) {
        if (left_out++ % 50 == 0) log::info("Effects: message {} of the other player left out ({} so far)", op, left_out);
        return;
    }
    puppet_inject_s2c(op, *b, delay_ms);
    if (shown++ < 30 || shown % 200 == 0) {
        log::info("Effects: the other player's {} 0x{:08X} given to our game ({} so far)",
                  op == fx::kOpElement     ? std::format("element, state {} to {},", (*b)[fx::kElementBefore],
                                                     (*b)[fx::kElementNow])
                  : op == fx::kOpApplyBuff ? std::string("buff")
                                           : std::string("end of buff"),
                  fx::get<uint32_t>(*b, 4), shown);
    }
}

bool fx_on_event(std::span<const uint8_t> event, int64_t ts_shift_ms, uint64_t delay_ms) {
    if (event.size() < 2) return false;
    const uint16_t op = fx::get<uint16_t>(event, 0);
    if (op == fx::kOpApplyBuff || op == fx::kOpUnapplyBuff || op == fx::kOpElement) {
        show_state(op, event.subspan(2), ts_shift_ms, delay_ms);
        return true;
    }
    if (!is_shot_op(op)) return false;
    static fx::PerSecond rate(kShotsPerS * 3 / 2);  // some may come bunched
    static uint32_t made = 0, refused = 0;
    auto b = fx::clean_shot(op, event.subspan(2), kPuppetPlayer, kPuppetPlayer);
    if (op == fx::kOpRemoveProjectile) {
        if (b && g_shots.remove(fx::get<uint32_t>(*b, fx::kGoneIndex))) puppet_inject_s2c(op, *b, delay_ms);
        return true;
    }
    const uint64_t clock = capture_game_clock_ms();
    if (!b || !clock || !rate.take(GetTickCount64())) {
        if (refused++ % 50 == 0) log::warn("Shots: one of the other player's left out ({} so far)", refused);
        return true;
    }
    if (!g_shots.add(fx::get<uint32_t>(*b, fx::kShotIndex))) return true;  // came twice
    fx::set_shot_clock(*b, ts_shift_ms, clock + delay_ms);
    puppet_inject_s2c(op, *b, delay_ms);
    if (made++ < 20 || made % 100 == 0) {
        log::info("Shots: the other player's no. {} (0x{:08X}, {} B) given to our game ({} so far)",
                  fx::get<uint32_t>(*b, fx::kShotIndex), fx::get<uint32_t>(*b, fx::kShotInfo), b->size(), made);
    }
    return true;
}

void fx_copy_loaded() { g_buffs = {}; }
void fx_new_partner() { g_shots = {}; }

bool fx_may_go_in(std::span<const uint8_t> packet) {
    if (packet.size() < 5 + 4 || fx::get<uint32_t>(packet, 5) != kPuppetPlayer) return true;
    const uint16_t op = fx::get<uint16_t>(packet, 0);
    // Asked again: the copy may have been taken away or loaded again since the message came.
    return (op != fx::kOpApplyBuff && op != fx::kOpUnapplyBuff) || copy_has_buff_component();
}

}  // namespace cdmp::net
