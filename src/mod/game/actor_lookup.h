#pragma once
// Finds an actor by its key in the client's actor manager and reads its
// rendered world position. Read-only, every hop guarded; returns nullopt
// whenever anything is missing (loading screens, actor not loaded yet).
// Recipe: docs/research/movimiento-remoto-cliente.md §7 (build 1.0.0.2976).

#include <cstdint>
#include <optional>
#include <string>

#include "common/protocol.h"

namespace cdmp::game {

std::optional<uintptr_t> find_actor(uint32_t key);

// The key of the nearest actor within `reach` metres of `spot` that `fits` takes; nullopt: none.
std::optional<uint32_t> actor_nearest(const proto::Vec3& spot, float reach, bool (*fits)(uint32_t, uintptr_t));

// The animation clips the actor holds of its own, for the log only: u32 at +0x168 of [[[actor+0x68]+0x40]+0xE8],
// the list the clip lookup 0xBFE730 searches (read in 1.0.0.4090's exe, never seen live). nullopt if unreadable.
std::optional<uint32_t> actor_clip_count(uint32_t key);

// World position of the actor's TransformSync (what is drawn), Y up. On a horse ours is relative to the horse and
// reads near the origin: for our own key the place noted above is given then.
std::optional<proto::Vec3> actor_world_position(uint32_t key);
// Its facing (TransformSync quaternion x, y, z, w); nullopt unless unit length.
std::optional<proto::Quat> actor_world_rotation(uint32_t key);
// Both with one actor lookup (the host samples up to 48 enemies twice a second).
bool actor_world_transform(uint32_t key, proto::Vec3& pos, proto::Quat& rot);
// The fields of its TransformSync that decide whether movement samples move it, as one
// log fragment (broadcast-servidor-movimiento.md section 3, offsets of the server's
// component, which the client shares for the position): field +0x28 (0xFFFF = none: no
// Move applies), frozen +0x3DC, pending corrections +0x5B8, last tick +0x18 and the
// time of the previous position +0x5C0. "no actor" / "no TransformSync" when missing.
std::string transform_sync_diag(uint32_t key);
// The byte at mc+0xF0: the actor's movement method (1.0.0.4090 registers WallUp 5, RideOn 6, RideOff 7); for the log
// only. nullopt if unreadable.
std::optional<uint8_t> actor_move_method(uint32_t key);
// TS+0x3DC, the game's frozen flag (1 = Moves ignored); nullopt if unreadable.
std::optional<uint8_t> transform_sync_frozen(uint32_t key);
// The client's position buffer of a network-driven actor, as one log fragment
// (movimiento-remoto-cliente.md section 2, offsets of build 2976, unverified on
// 3850): control mode flags [[CC+0x60]+0x10], owner user actor+0x90, movement
// method mc+0xF0, buffer mc+0x3D0 (done, count, capacity, the last interpolated
// sample +0x18, the first and last samples with their timestamps) and
// TransformSync +0x534 (the last network position). Raw numbers: wrong offsets
// show as garbage, not a crash.
std::string interp_diag(uint32_t key);

}  // namespace cdmp::game
