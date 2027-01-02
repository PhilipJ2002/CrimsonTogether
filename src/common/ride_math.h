#pragma once
// Riding: which actions are riding ones, and where a rider and the horse really are.
//
// A Move that hangs on a parent (game 4090, layout checks of 31-12 on both PCs): +0x04/+0x10 are the
// place RELATIVE to the parent (the seat), Path.local +0x4C/+0x58 is the PARENT's own world place, and
// Path.world a small constant that is no place at all. So
//   rider = parent * seat,   horse = Path.local as it is.
// Until 0.6.0 Path.world was taken for the horse: its copy stayed where it was mounted while the rider rode on.
// Quaternions are x, y, z, w (the game's order in Moves).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace cdmp::ride_math {

// Riding actions of a rider (StartAction upper/lower). An action's number is the lookup3 hash of its name in
// small letters, seed 0xC5EDE, so the names are certain. "wait_default" (0x26107D3C) and "wait_idle"
// (0x25DC7FB9) stood here until 0.6.0: every standing player and NPC plays those, on a horse or not.
inline constexpr uint32_t kRideActions[] = {
    0x91605616u,  // ride_on_l
    0x99826678u,  // ride_on_b
    0x375D7006u,  // ride_wait_move
    0xC6DDF6E0u,  // ride_wait_fall
    0x2314EBB4u,  // ride_move_walk
    0x096695FBu,  // ride_move_walk_start
    0xA9BEA4B7u,  // ride_move_walk_stop
    0x4C56378Eu,  // ride_move_run
    0xF79C7424u,  // wait_horse_ride
};
inline bool is_ride_action(uint32_t id) {
    return std::find(std::begin(kRideActions), std::end(kRideActions), id) != std::end(kRideActions);
}

struct V3 {
    float x = 0, y = 0, z = 0;
};
struct Q {
    float x = 0, y = 0, z = 0, w = 1;
};

inline Q mul(const Q& a, const Q& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline Q conj(const Q& q) { return {-q.x, -q.y, -q.z, q.w}; }
inline V3 rotate(const Q& q, const V3& v) {
    const Q p{v.x, v.y, v.z, 0.0f};
    const Q r = mul(mul(q, p), conj(q));
    return {r.x, r.y, r.z};
}
inline float norm(const Q& q) { return std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w); }

struct Pose {
    V3 p;
    Q q;
};

// As they get on or off, some Moves carry a place kilometres away (11,080 to 11,371 m on 31-12, the height
// doubled): the copy went there and was gone until its next reload. A place further than this from their own
// state position is none. Their Moves can be a second older than the state: a gallop is 20 m by then.
inline constexpr float kPlaceAgreeM = 50.0f;
inline bool agrees(const V3& p, const V3& state) {
    const float d = std::hypot(p.x - state.x, p.z - state.z);
    return std::isfinite(p.y) && d <= kPlaceAgreeM;  // false for NaN too
}

// A rider 1 to 3 m above their horse and under 2 m beside it still sits on it, whatever their Move hangs on
// (31-12: 1.5 to 2.1 m above, 0.5 to 0.8 m beside). Higher they climbed away. False for NaN, so for a horse whose
// place is not known.
// shortcut: stepping off onto something 1 to 3 m high counts as the saddle until they walk away, climb or drop.
inline bool in_saddle(const V3& rider, const V3& horse) {
    const float up = rider.y - horse.y;
    return up > 1.0f && up < 3.0f && std::hypot(rider.x - horse.x, rider.z - horse.z) < 2.0f;
}

// `now` is where the horse was some places ago and it has been away since: what a warping horse's samples look
// like. `before` is oldest first.
inline bool there_and_back(const V3* before, size_t n, const V3& now) {
    bool away = false;
    while (n--) {
        const float d = std::hypot(before[n].x - now.x, before[n].y - now.y, before[n].z - now.z);
        if (d > 0.3f) away = true;
        else if (away && d < 0.15f) return true;
    }
    return false;
}

// Where someone on a parent is: parent * seat when that agrees with their state position, else the state
// position (another parent may use another layout).
inline Pose on_parent(const Pose& parent, const Pose& seat, const V3& state) {
    const Q q = mul(parent.q, seat.q);
    if (!(std::fabs(norm(q) - 1.0f) <= 0.05f)) return {state, {}};
    const V3 o = rotate(parent.q, seat.p);
    const V3 p{parent.p.x + o.x, parent.p.y + o.y, parent.p.z + o.z};
    return {agrees(p, state) ? p : state, q};
}

}  // namespace cdmp::ride_math
