#pragma once
// Where the game shows an enemy copy, in the MoveData (move_parent.h) of the Moves and actions made for it.
//
// Since 1.0.0.4090 the game takes it from the MoveData's last pair alone: rotation +0xB4, position +0xC4. Read off
// the game (MoveActorAck 0xD1EDC0 and StartActionAck 0xD12B00 fill the actor's position buffer, 0x1475E80, from it)
// and run on our own bytes: Moves that left the pair zero, as flatten() did, moved the copy to the map origin from
// its first one on (second evening: 0xB01F0001 11 km away, 0xB01F000B 0.16 of the way, then (0, 0, 0)).

#include <cmath>
#include <cstring>
#include <vector>

#include "common/move_parent.h"

namespace cdmp::enemy_copy {

using move_parent::kShownPos;
using move_parent::kShownRot;
using move_parent::place;

// The place in the world the MoveData at `base` shows. False if it names none: relative to a player who holds the
// enemy (it reads at the map origin), not a number, no rotation, or `v` too short.
inline bool shown(const std::vector<uint8_t>& v, size_t base, float pos[3], float rot[4]) {
    if (base + move_parent::kEnd > v.size()) return false;
    std::memcpy(pos, v.data() + base + kShownPos, 12);
    std::memcpy(rot, v.data() + base + kShownRot, 16);
    const float n = rot[0] * rot[0] + rot[1] * rot[1] + rot[2] * rot[2] + rot[3] * rot[3];
    return std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2]) && !move_parent::near_origin(pos) &&
           n > 0.8f && n < 1.2f;
}

// Writes the place shown and nothing else. False if `v` is too short.
inline bool show(std::vector<uint8_t>& v, size_t base, const float pos[3], const float rot[4]) {
    if (base + move_parent::kEnd > v.size()) return false;
    std::memcpy(v.data() + base + kShownRot, rot, 16);
    std::memcpy(v.data() + base + kShownPos, pos, 12);
    return true;
}

}  // namespace cdmp::enemy_copy
