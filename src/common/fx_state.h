#pragma once
// The other effects a player shows (fx_relay.h uses it): buffs, elemental states (wet, burning ...) and the place
// the rope is hooked to. Pure logic, unit-tested. Layouts: build 1.0.0.4090, read in the client's handlers.
//   ApplyBuffAck / UnapplyBuffAck (exe+0xDF8270, exe+0xDF8690): +0x00, +0x1C who has it | +0x14 its number |
//     +0x18, +0x21 (a tag byte, the actor at +0x22) who gave it | +0x29 vec3 | +0x39, +0x41 u64 server clock ms
//   UpdateElementalAck (exe+0xD395B0 -> exe+0x76CCA0): +0x00 who | +0x04 element | +0x10 state before, +0x11 state
//     now (the look changes only when they differ) | +0x12 u64 rising per element | +0x1A vec3 | +0x26 who did it
//   RemoteCatchResultAck: offsets.h kRelayedAcks

#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

#include "common/fx_shot.h"

namespace cdmp::fx {

inline constexpr uint16_t kOpApplyBuff = 2872, kOpUnapplyBuff = 2696, kOpElement = 2800;
inline constexpr size_t kBuffNumber = 0x14, kBuffClocks[] = {0x39, 0x41};
inline constexpr size_t kElementBefore = 0x10, kElementNow = 0x11;
inline constexpr size_t kRopeSlot = 0x04, kRopeType = 0x05, kRopeClass = 0x09, kRopeActor = 0x0A, kRopeScene = 0x0E,
                        kRopePiece = 0x1E, kRopePoint = 0x26, kRopeSize = 97;

// Lost, these would leave something behind for good: a burning copy, an arrow in the air.
constexpr bool must_arrive(uint16_t op) { return op == kOpRemoveProjectile || op == kOpElement; }

// A buff's two server clocks moved by `shift`, theirs to ours; one that is not a time (0, "for ever") stays.
inline void shift_buff_clocks(Bytes& b, int64_t shift, uint64_t now) {
    constexpr uint64_t kDay = 86'400'000;
    for (size_t at : kBuffClocks) {
        const uint64_t t = get<uint64_t>(b, at) + static_cast<uint64_t>(shift);
        if (t + kDay > now && t < now + kDay && get<uint64_t>(b, at)) put(b, at, t);
    }
}

// The receiver's look at a buff of the other player (as their game sent it), made to name their copy `as` only.
// `shift`: their server clock to ours; a time that is not one (0, "for ever") stays.
inline std::optional<Bytes> clean_buff(std::span<const uint8_t> in, uint32_t as, int64_t shift, uint64_t now) {
    if (in.size() != 77 || !net::keys::is_class(get<uint32_t>(in, 0), net::keys::kClassPlayer) ||
        !finite_floats(in, 0x29, 0x35)) {
        return std::nullopt;
    }
    Bytes b(in.begin(), in.end());
    put(b, 0x00, as);
    put(b, 0x1C, as);
    for (size_t at : {size_t{0x18}, size_t{0x22}, size_t{0x21}}) {
        if (net::keys::is_actor_key(get<uint32_t>(b, at))) put(b, at, as);
    }
    shift_buff_clocks(b, shift, now);
    return b;
}

// Both sides: a change of an elemental state of `owner`. The game repeats the state many times a second with nothing
// new in it; those floods came right before the copy froze (offsets.h kRelayStateAcks) and show nothing.
inline std::optional<Bytes> clean_element(std::span<const uint8_t> in, uint32_t owner, uint32_t as) {
    if (in.size() != 118 || get<uint32_t>(in, 0) != owner || in[kElementBefore] == in[kElementNow] ||
        !finite_floats(in, 0x1A, 0x26)) {
        return std::nullopt;
    }
    Bytes b(in.begin(), in.end());
    put(b, 0x00, as);
    if (net::keys::is_actor_key(get<uint32_t>(b, 0x26))) put(b, 0x26, as);
    return b;
}

// A rope on something the other PC cannot find by its id: a rock or a wall (a piece of our physics world, the place
// is relative to it) or an actor. A tree goes by its scene id, a far point is one of the world already.
inline bool rope_needs_place(std::span<const uint8_t> b) {
    if (b.size() != kRopeSize || b[kRopeSlot] != 0 || b[kRopeType] != 0 || b[kRopeClass] > 2) return false;
    if (b[kRopeClass] != 2) return true;
    return std::all_of(b.begin() + kRopeScene, b.begin() + kRopePiece, [](uint8_t x) { return x == 0; }) &&
           std::fabs(get<float>(b, kRopePoint)) <= 1000.0f && std::fabs(get<float>(b, kRopePoint + 8)) <= 1000.0f;
}

// The same rope, hooked to a point of the world: no actor, no scene object, no piece (exe+0x6DBAD0 then takes the
// point as it is).
inline Bytes rope_at(std::span<const uint8_t> in, const float (&world)[3]) {
    Bytes b(in.begin(), in.end());
    b[kRopeClass] = 2;
    std::fill(b.begin() + kRopeActor, b.begin() + kRopePiece, uint8_t{0});
    put(b, kRopePiece, ~uint64_t{0});
    put(b, kRopePoint, world);
    return b;
}

}  // namespace cdmp::fx
