#include "mod/net/pair_share.h"

#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <utility>

#include "common/pair_state.h"
#include "mod/game/actor_lookup.h"
#include "mod/game/offsets.h"
#include "mod/log.h"
#include "mod/net/aggro_test.h"
#include "mod/net/guest_hits.h"
#include "mod/net/local_capture.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/troc_sniffer.h"

namespace cdmp::net {
namespace {

namespace off = cdmp::game::build_4090;
using Bytes = std::vector<uint8_t>;

constexpr uint16_t kOpVaryHPAck = 2352;            // +0 key | +4 stat | +8 i64 hp | +0x18 i64 max | +0x54 source
constexpr uint16_t kOpNotifyHandleDeadAck = 2664;  // u32 dead | ...
constexpr uint16_t kOpGameLoadingStartReq = 3125;
constexpr uint32_t kStatHP = 0x000F4240;

std::mutex g_mutex;
pairs::Book g_book;                     // under g_mutex
std::map<uint32_t, uint8_t> g_carries;  // under g_mutex: loaded mounts (5) and objects (7), which may carry one
std::optional<Bytes> g_out;             // network thread
std::atomic<bool> g_down{false};        // our player is dead

uint32_t u32_at(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
int64_t i64_at(const uint8_t* p) {
    int64_t v;
    std::memcpy(&v, p, 8);
    return v;
}

// What the book needs of the game, for one step.
struct Game {
    std::optional<proto::Vec3> us, them;

    pairs::Book::Near near_of(uint32_t key) const {
        const auto at = game::actor_world_position(key);
        if (!at) return {};
        return {enemy_load::flat_distance(*at, *us) < pairs::kNearM,
                them && enemy_load::flat_distance(*at, *them) < pairs::kNearM};
    }
    // Named as nobody's: our server answers with source 0 (pieza4-dano-servidor.md section 2.d), so it is
    // not taken for a blow of our player's.
    bool hurt(uint32_t key, int64_t x1000) const {
        Bytes p(5 + 16);
        const uint16_t op = off::kOpVaryStatByAccInputReq, len = 16;
        const int64_t delta = -x1000;
        std::memcpy(p.data(), &op, 2);
        std::memcpy(p.data() + 3, &len, 2);
        std::memcpy(p.data() + 5, &key, 4);
        std::memcpy(p.data() + 9, &kStatHP, 4);
        std::memcpy(p.data() + 13, &delta, 8);
        return sniffer_inject_c2s(std::move(p));
    }
    bool finish(uint32_t key) const { return guest_hits_finish(key); }
    void tell(const std::string& label, const std::string& text) const { log::info("Pair: {}: {}", label, text); }
};

}  // namespace

void pairs_observe_s2c(const uint8_t* packet, size_t size) {
    if (size < 5 + 4) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    const uint8_t* p = packet + 5;
    const size_t n = size - 5;
    if (op == off::kOpActorLoadDataAck) {
        std::lock_guard lock(g_mutex);
        if (g_carries.size() > 20000) g_carries.clear();
        const auto type_of = [](uint32_t key) {
            const auto c = g_carries.find(key);
            return c == g_carries.end() ? uint8_t{0} : c->second;
        };
        for (size_t at = 0; at + 7 <= n;) {  // u16 length | u8 type | u32 key | ...
            uint16_t len;
            std::memcpy(&len, p + at, 2);
            if (len < 5 || at + 2 + len > n) break;
            const std::span<const uint8_t> load(p + at, size_t{2} + len);
            const uint32_t key = u32_at(load.data() + 3);
            if (load[2] == 5 || load[2] == 7) g_carries[key] = load[2];
            else g_carries.erase(key);
            g_book.on_load(key, pairs::classify(load, type_of));
            at += load.size();
        }
    } else if (op == kOpVaryHPAck && n >= 0x58 && u32_at(p + 4) == kStatHP) {
        const uint32_t key = u32_at(p), own = capture_own_player_key();
        const int64_t hp = i64_at(p + 8);
        if (own && key == own) {
            if (hp > 0) g_down = false;
            return;
        }
        std::lock_guard lock(g_mutex);
        g_book.on_hp(key, hp, i64_at(p + 0x18), own && u32_at(p + 0x54) == own);
    } else if (op == kOpNotifyHandleDeadAck) {
        const uint32_t key = u32_at(p);
        if (key == capture_own_player_key()) {
            g_down = true;
            return;
        }
        std::lock_guard lock(g_mutex);
        g_book.on_dead(key);
    } else if (op == off::kOpRemoveActorAck && n >= 10 && p[0] == 4) {  // 04 | u32 | u8 reason | n x u32 key
        std::lock_guard lock(g_mutex);
        for (size_t i = 6; i + 4 <= n; i += 4) {
            g_carries.erase(u32_at(p + i));
            g_book.on_removed(u32_at(p + i));
        }
    }
}

void pairs_observe_c2s(const uint8_t* packet, size_t size) {
    if (size < 5) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    if (op != kOpGameLoadingStartReq) return;
    g_down = false;
    std::lock_guard lock(g_mutex);
    g_carries.clear();
    g_book.on_world_loading();
}

void pairs_tick(bool in_world, uint32_t now_ms) {
    static uint32_t s_step_ms = 0;
    if (now_ms - s_step_ms < pairs::kStepMs) return;
    s_step_ms = now_ms;
    Game game;
    if (const uint32_t own = capture_own_player_key(); in_world && own) {
        game.us = game::actor_world_position(own);
        game.them = puppet_remote_position();  // not their copy, which stays behind while they ride
    }
    // The read fails for an instant now and then: what we know stays, or one that dies just then would not be
    // told. A world left behind is cleared by its own message.
    if (!game.us) return;
    const bool ready = game.them && !g_down && !aggro_copy_dead() && !puppet_local_paused() &&
                       !sniffer_world_loading();
    std::lock_guard lock(g_mutex);
    g_book.step(now_ms, ready, game);
    if (auto m = g_book.report()) g_out = std::move(m);
}

std::optional<Bytes> pairs_take_outgoing() { return std::exchange(g_out, std::nullopt); }

void pairs_on_message(const Bytes& bytes, uint32_t) {
    std::lock_guard lock(g_mutex);
    static int s_bad = 0;
    if (!g_book.on_message(bytes) && s_bad++ < 5) {
        log::warn("Pair: a message of the other player's ({} bytes) could not be read", bytes.size());
    }
}

void pairs_reset() {
    std::lock_guard lock(g_mutex);
    g_book.forget_partner();
    g_out.reset();
}

}  // namespace cdmp::net
