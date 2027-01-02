#pragma once
// EventKind::EnemyPos: where the enemies are that the other player has copies of, up to 25 in one event. With one
// datagram for each, some 20 moving enemies took all that the relay lets through (relay.h, kPacketsPerSecond), and
// it drops the rest without a word. Pure logic, unit-tested.

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "common/protocol.h"

namespace cdmp::enemy_pos {

struct Sample {
    uint32_t copy = 0;
    uint64_t ts = 0;           // the sender's game clock, ms
    std::array<float, 7> at{};  // position x, y, z; rotation x, y, z, w
};

// Behind the others in the last event of `out` while it has room.
inline void append(std::vector<proto::GameEvent>& out, const Sample& s) {
    if (out.empty() || out.back().kind != proto::EventKind::EnemyPos ||
        out.back().payload.size() + proto::kEnemyPosEventSize > proto::kMaxEventPayload) {
        out.push_back({proto::EventKind::EnemyPos, {}});
    }
    auto& payload = out.back().payload;
    const size_t n = payload.size();
    payload.resize(n + proto::kEnemyPosEventSize);
    std::memcpy(payload.data() + n, &s.copy, 4);
    std::memcpy(payload.data() + n + 4, &s.ts, 8);
    std::memcpy(payload.data() + n + 12, s.at.data(), 28);
}

// All of an event's, in their order; none if its size is not one that append() makes. Whoever takes them checks
// what they say.
inline std::vector<Sample> decode(std::span<const uint8_t> payload) {
    std::vector<Sample> out;
    if (payload.size() % proto::kEnemyPosEventSize) return out;
    for (size_t n = 0; n < payload.size(); n += proto::kEnemyPosEventSize) {
        Sample s;
        std::memcpy(&s.copy, payload.data() + n, 4);
        std::memcpy(&s.ts, payload.data() + n + 4, 8);
        std::memcpy(s.at.data(), payload.data() + n + 12, 28);
        out.push_back(s);
    }
    return out;
}

}  // namespace cdmp::enemy_pos
