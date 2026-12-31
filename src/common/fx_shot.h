#pragma once
// A player's arrows and thrown things on the other PC: the two messages with which the game's server shows a
// projectile to everybody near (fx_relay.h uses it). Pure logic, unit-tested.
//
// Layouts: build 1.0.0.4090, read in the client's parsers (exe+0xDD2280 and exe+0xDD2640) and in the server's
// builder of the message (exe+0x251CB90).
//   CreateProjectileAck: +0x00 owner | +0x15 parent | +0x6E, +0x72 what it is (+0x72: ProjectileInfo key, 0 = not an
//     arrow) | +0x76 owner, +0x7A its number | +0x7E shape | +0x86 u64 server clock ms | +0x8E.. four actors
//     (owner, owner, target, owner) | from +0xBB by shape
//   RemoveProjectileAck: +0x00 owner | +0x04 owner, +0x08 number | +0x24 parent | places

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iterator>
#include <optional>
#include <span>
#include <vector>

#include "common/keys.h"
#include "common/loot_request.h"

namespace cdmp::fx {

using loot::get;
using loot::put;
using Bytes = std::vector<uint8_t>;

inline constexpr uint16_t kOpCreateProjectile = 2958, kOpRemoveProjectile = 2992;
inline constexpr size_t kShotInfo = 0x72, kShotOwner = 0x76, kShotIndex = 0x7A, kShotShape = 0x7E, kShotClock = 0x86;
inline constexpr size_t kGoneOwner = 0x04, kGoneIndex = 0x08, kGoneSize = 81;

// What follows the common part, by shape: where another actor's key sits (0 = nowhere) and which bytes are floats.
struct Shape {
    uint16_t size;
    uint8_t shape;  // ignored for an arrow
    bool arrow;
    uint16_t actor;
    struct { uint16_t from, to; } floats[2];
};
inline constexpr Shape kShapes[] = {
    {396, 0, true, 0xF7, {{0xBB, 0xF7}, {0xFB, 0x153}}},
    {275, 2, false, 0xD7, {{0xBB, 0xD7}, {0xDB, 0x113}}},
    {279, 3, false, 0xEB, {{0xBB, 0xEB}, {0xEF, 0x117}}},
    {256, 6, false, 0, {{0xBF, 0xE7}, {0xEC, 0x100}}},
    {257, 7, false, 0, {{0xC1, 0xF5}, {0xFD, 0x101}}},
    {218, 8, false, 0, {{0xC6, 0xDA}}},
    {255, 9, false, 0, {{0xBB, 0xFF}}},
};

// A collision (loot_request.h): a hit with nothing to see, such as the mod's default finishing hit. Not a shot to show.
inline bool is_collision(std::span<const uint8_t> b) {
    return b.size() >= kShotInfo + 4 &&
           (get<uint32_t>(b, 0x6E) == loot::kProjectile || get<uint32_t>(b, kShotInfo) == loot::kProjectile);
}

// A number, and not far outside the world: what goes on into the game's physics.
// shortcut: no captured shot was looked at for a larger "none" value; one would log "not a form we know".
inline bool finite_floats(std::span<const uint8_t> b, size_t from, size_t to) {
    for (; from + 4 <= to; from += 4) {
        if (!(std::fabs(get<float>(b, from)) <= 1e7f)) return false;  // false for NaN too
    }
    return true;
}

// Both sides check the same: `owner` is the only actor it may name, any other becomes nobody (the other world has
// its own keys; the target only steers it, and it flies to its point without one).
// nullopt: not a message of these, or one with something in it that no game sends.
inline std::optional<Bytes> clean_shot(uint16_t op, std::span<const uint8_t> in, uint32_t owner, uint32_t as) {
    Bytes b(in.begin(), in.end());
    const auto actor = [&](size_t at) {
        const uint32_t v = get<uint32_t>(b, at);
        if (v == owner) put(b, at, as);
        else if (net::keys::is_actor_key(v)) put(b, at, uint32_t{0});
    };
    if (op == kOpRemoveProjectile) {
        if (b.size() != kGoneSize || get<uint32_t>(b, 0) != owner || get<uint32_t>(b, kGoneOwner) != owner ||
            !finite_floats(b, 0x0C, 0x24) || !finite_floats(b, 0x28, 0x50)) {
            return std::nullopt;
        }
        for (size_t at : {size_t{0}, kGoneOwner, size_t{0x24}}) actor(at);
        return b;
    }
    if (op != kOpCreateProjectile || b.size() < 0xBB) return std::nullopt;
    const bool arrow = get<uint32_t>(b, kShotInfo) != 0;
    const auto s = std::find_if(std::begin(kShapes), std::end(kShapes), [&](const Shape& k) {
        return k.size == b.size() && k.arrow == arrow && (arrow || k.shape == b[kShotShape]);
    });
    if (s == std::end(kShapes) || get<uint32_t>(b, 0) != owner || get<uint32_t>(b, kShotOwner) != owner ||
        is_collision(b) ||
        !finite_floats(b, 0x21, 0x2D) || !finite_floats(b, 0x35, 0x6D)) {
        return std::nullopt;
    }
    for (const auto& [from, to] : s->floats) {
        if (!finite_floats(b, from, to)) return std::nullopt;
    }
    for (size_t at : {size_t{0}, size_t{0x15}, kShotOwner, size_t{0x8E}, size_t{0x92}, size_t{0x96}, size_t{0x9A}}) {
        actor(at);
    }
    if (s->actor) actor(s->actor);
    return b;
}

// The sender's server clock in ours: `shift` as for its movement; `due`, our clock when it is shown, if that is off.
inline void set_shot_clock(Bytes& b, int64_t shift, uint64_t due) {
    const uint64_t t = get<uint64_t>(b, kShotClock) + static_cast<uint64_t>(shift);
    const bool near_due = t + 2000 > due && t < due + 2000;
    put(b, kShotClock, near_due ? t : due);
}

// The other player's shots shown here: each once, and only what is shown is taken away.
class ShownShots {
public:
    bool add(uint32_t index) {
        if (std::find(shown_.begin(), shown_.end(), index) != shown_.end()) return false;
        shown_.push_back(index);
        if (shown_.size() > 128) shown_.pop_front();
        return true;
    }
    bool remove(uint32_t index) { return std::erase(shown_, index) != 0; }

private:
    std::deque<uint32_t> shown_;
};

// At most `per_s` in each second.
class PerSecond {
public:
    explicit PerSecond(uint32_t per_s) : per_s_(per_s) {}
    bool take(uint64_t now_ms) {
        if (now_ms - from_ >= 1000) from_ = now_ms, n_ = 0;
        return n_++ < per_s_;
    }

private:
    uint32_t per_s_, n_ = 0;
    uint64_t from_ = 0;
};

}  // namespace cdmp::fx
