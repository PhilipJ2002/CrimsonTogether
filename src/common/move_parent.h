#pragma once
// A Move's (and StartAction's) MoveData with its parent taken away.
//
// Build 3850 moved the parent key to MoveData+0x44, just before Path.local
// (+0x4C), which holds the position RELATIVE to that parent: a rider's on
// the horse, an enemy's on the player it fights. The copy drops parents it
// cannot use (the sender's horse that did not load here, a player of the
// sender's world), and the relative position then read as a world one: the
// copy stood at, or glided to and from, the map origin (live 0.5.5 logs:
// enemy copies at (0,0,0) in combat, the other player's copy "stuck 19 km
// from where its moves put it" after a fast travel on horseback).
//
// Since 1.0.0.4090 the game shows an actor at the MoveData's last pair and at
// nothing else (MoveActorAck 0xD1EDC0 and StartActionAck 0xD12B00 fill the
// position buffer, 0x1475E80, from it): left zero, it is the map origin.
//
// flatten() writes what a MoveData with no parent carries: Path.local = the
// world transform, scale 1, Path.world none, and the same place as the one shown.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace cdmp::move_parent {

// Offsets from the start of the MoveData: 0 in a Move, Req 0x8A in a
// StartAction (Ack 0x8B, after the Ack's extra byte).
inline constexpr size_t kWorldPos = 0x04;
inline constexpr size_t kWorldRot = 0x10;
inline constexpr size_t kParent = 0x44;
inline constexpr size_t kLocalPos = 0x4C;
inline constexpr size_t kLocalRot = 0x58;
inline constexpr size_t kLocalScale = 0x68;
inline constexpr size_t kPathWorld = 0x8C;
inline constexpr size_t kPathWorldLen = 0x44;
inline constexpr size_t kShownRot = 0xB4;
inline constexpr size_t kShownPos = 0xC4;
inline constexpr size_t kEnd = kPathWorld + kPathWorldLen;
static_assert(kPathWorld + 12 + 16 + 12 == kShownRot && kShownPos + 12 == kEnd);

// No one plays this close to the map origin: there a position is a relative
// one (or none at all).
inline constexpr float kNearOrigin = 100.0f;

inline bool near_origin(const float p[3]) {
    return std::fabs(p[0]) < kNearOrigin && std::fabs(p[2]) < kNearOrigin;
}

// An actor's own transform while it hangs on a parent (the saddle): a place relative to that, not one in the
// world (host log 31-12 13:03:31: itself at (-0.1, 1.5, 0.5), riding at (-10292, 544, -4228)). The loading
// park (0, 1000, 0) is not one.
inline bool is_seat(const float p[3]) { return near_origin(p) && std::fabs(p[1]) < kNearOrigin; }

inline bool has_parent(const std::vector<uint8_t>& v, size_t base) {
    if (base + kParent + 8 > v.size()) return false;
    for (size_t i = 0; i < 8; ++i) {
        if (v[base + kParent + i] != 0xFF) return true;
    }
    return false;
}

// The world position of the MoveData (nullopt: too short or not finite).
inline std::optional<std::array<float, 3>> world_pos(const std::vector<uint8_t>& v, size_t base) {
    if (base + kWorldPos + 12 > v.size()) return std::nullopt;
    std::array<float, 3> p;
    std::memcpy(p.data(), v.data() + base + kWorldPos, 12);
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return std::nullopt;
    return p;
}

// Takes the parent away. A world position at the map origin (relative too)
// becomes `last_good`, the copy's last real one, when there is one.
// Returns false (and changes nothing) when v is too short.
inline bool flatten(std::vector<uint8_t>& v, size_t base, const float* last_good) {
    if (base + kEnd > v.size()) return false;
    uint8_t* m = v.data() + base;
    float p[3];
    std::memcpy(p, m + kWorldPos, sizeof p);
    if (last_good && (!std::isfinite(p[0]) || near_origin(p)) && !near_origin(last_good)) {
        std::memcpy(m + kWorldPos, last_good, sizeof p);
    }
    std::memset(m + kParent, 0xFF, 8);
    std::memcpy(m + kLocalPos, m + kWorldPos, 12);
    std::memcpy(m + kLocalRot, m + kWorldRot, 16);
    const float one[3] = {1.0f, 1.0f, 1.0f};
    std::memcpy(m + kLocalScale, one, sizeof one);
    const float none[10] = {0, 0, 0, 0, 0, 0, 1, 1, 1, 1};  // position, rotation, scale: the game's own default
    std::memcpy(m + kPathWorld, none, sizeof none);
    std::memcpy(m + kShownRot, m + kWorldRot, 16);
    std::memcpy(m + kShownPos, m + kWorldPos, 12);
    return true;
}

// The MoveData at `base` says only this: here, this way round, hanging from nothing. False if `v` is too short.
inline bool place(std::vector<uint8_t>& v, size_t base, const float pos[3], const float rot[4]) {
    if (base + kEnd > v.size()) return false;
    std::memcpy(v.data() + base + kWorldPos, pos, 12);
    std::memcpy(v.data() + base + kWorldRot, rot, 16);
    return flatten(v, base, nullptr);
}

// The game's last Move (`v`, from its start) made to say we are at `pos`, `rot` now: the sender's filler while
// the game sends none. On a parent (a mount) +0x04 is the seat, relative to it, and Path.local the parent's own
// place (ride_math.h): the seat stays and the parent goes the way we went since that Move. Writing our place
// into both put the other game's horse where its rider sits (31-12). False if `v` is too short.
// shortcut: on a parent it goes by how we went: a new seat pose of 25 cm or more within a pause moves the mount
// too (getting off: until the first Move on foot, then the horse's own place is sent), and it is not turned. The
// layout is checked on horses only (another parent's copy goes by our state position when the result is over 50 m
// off). Read the mount's own place instead if a log shows any of these.
inline bool move_to(std::vector<uint8_t>& v, const float pos[3], const float rot[4]) {
    if (v.size() < kEnd) return false;
    uint8_t* m = v.data();
    if (has_parent(v, 0)) {
        float shown[3], parent[3];
        std::memcpy(shown, m + kShownPos, sizeof shown);
        std::memcpy(parent, m + kLocalPos, sizeof parent);
        for (int i = 0; i < 3; ++i) parent[i] += pos[i] - shown[i];
        std::memcpy(m + kLocalPos, parent, sizeof parent);
    } else {
        std::memcpy(m + kWorldPos, pos, 12);
        std::memcpy(m + kWorldRot, rot, 16);
        std::memcpy(m + kLocalPos, pos, 12);  // second copy (equal when moving)
        std::memcpy(m + kLocalRot, rot, 16);
    }
    std::memcpy(m + kShownPos, pos, 12);  // the one the other game shows
    std::memcpy(m + kShownRot, rot, 16);
    return true;
}

// Where a Move says its actor is in the world.
inline size_t world_at(const std::vector<uint8_t>& v) { return has_parent(v, 0) ? kShownPos : kWorldPos; }

// With no parent: a position at the map origin is not one (a relative read
// on the sender's side); the last real one stands in. True if it did.
inline bool fix_origin(std::vector<uint8_t>& v, size_t base, const float* last_good) {
    if (!last_good || near_origin(last_good) || base + kEnd > v.size()) return false;
    const auto p = world_pos(v, base);
    if (p && !near_origin(p->data())) return false;
    std::memcpy(v.data() + base + kWorldPos, last_good, 12);
    std::memcpy(v.data() + base + kLocalPos, last_good, 12);
    std::memcpy(v.data() + base + kShownPos, last_good, 12);
    return true;
}

// 0.5.78: the rider is off the horse at `off`; the copy stands at `copy` (nullptr = not in the world).
// Keep it (no reload) when it is in the world, not at the map origin and within keep_dist metres
// on the ground. Returns the distance kept at, or -1 for "load it again at their place".
inline float follow_exit_keep(const float* copy, const float off[3], float keep_dist) {
    if (!copy || near_origin(copy) || near_origin(off)) return -1.0f;
    const float dx = copy[0] - off[0], dz = copy[2] - off[2];
    const float d = std::sqrt(dx * dx + dz * dz);
    return d <= keep_dist ? d : -1.0f;
}

// 0.5.94: the wait before the next ride-follow reload. A reload of a rider's copy (no horse copy here)
// mostly ends back at the map origin within seconds (0.5.52-0.5.80: 9 of 10 follow reloads in most
// logs; Hunter watching a player 12-12 22:11, 0.5.76: one every 4 s, 48 in 10 min - the partner blinked
// in for 2 s each time; METALList 0.5.80 past 50). After 2 such reloads in a row the wait doubles
// (8, 16, 32 s) up to max_ms; a reload that sticks, or getting off the horse, starts it over.
inline uint64_t follow_reload_gap_ms(uint32_t origin_streak, uint64_t base_ms = 4000, uint64_t max_ms = 60000) {
    if (origin_streak < 2) return base_ms;
    const uint32_t shift = origin_streak - 1 > 5 ? 5 : origin_streak - 1;
    const uint64_t g = base_ms << shift;
    return g > max_ms ? max_ms : g;
}

// 0.5.95: may a ride-follow reload go ahead when the copy is only behind (still standing, visible, where they
// got on)? Since 0.5.52 a copy loaded while its player rides ended at the map origin after 93 of 99 such reloads
// (all builds 0.5.52-0.5.94; 21 of 21 stuck before 0.5.52): the reload turned a visible copy into a lost one.
// Judged per game from what the reloads did: yes until one failed, then only while more worked than failed.
inline bool follow_behind_reload_ok(uint32_t worked, uint32_t failed) {
    return failed == 0 || worked > failed;
}

}  // namespace cdmp::move_parent
