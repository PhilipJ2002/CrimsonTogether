#pragma once
// [coop] show_bag: the thing docked on a player that loads with the character (the "body" load, a gimmick) coming off
// and on again. Whether that thing is the backpack is not proven (docs/research/mochila.md). Pure logic, unit-tested.
// Layouts: build 1.0.0.4090, read in the client's handlers, which do nothing for a key they do not have and for a
// child that is not that parent's:
//   AttachDockingChildActorAck (exe+0xD18390): u8 4 | u32 parent | u8 flag | n x u32 child
//   DetachFromDockingParentActorAck (exe+0xD18A70): u32 child | u32 parent

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

namespace cdmp::bag {

inline constexpr uint16_t kOpAttach = 2224, kOpDetach = 2280;
constexpr bool is_op(uint16_t op) { return op == kOpAttach || op == kOpDetach; }

// The message `in` if it is about `body` on `player`, made about `as_body` on `as_player` and nothing else (an
// attach's other children are left out). Also the check on what comes from the network.
inline std::optional<std::vector<uint8_t>> dock(uint16_t op, std::span<const uint8_t> in, uint32_t player,
                                                uint32_t body, uint32_t as_player, uint32_t as_body) {
    const auto at = [&](size_t i) {
        uint32_t v = 0;
        std::memcpy(&v, in.data() + i, 4);
        return v;
    };
    std::vector<uint8_t> out;
    const auto put = [&](uint32_t v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        out.insert(out.end(), p, p + 4);
    };
    if (!player || !body) return std::nullopt;
    if (op == kOpDetach) {
        if (in.size() != 8 || at(0) != body || at(4) != player) return std::nullopt;
        put(as_body);
        put(as_player);
        return out;
    }
    if (op != kOpAttach || in.size() < 10 || (in.size() - 6) % 4 || in[0] != 4 || at(1) != player) return std::nullopt;
    for (size_t i = 6; i < in.size(); i += 4) {
        if (at(i) != body) continue;
        out.push_back(4);
        put(as_player);
        out.push_back(in[5] != 0);
        put(as_body);
        return out;
    }
    return std::nullopt;
}

// The other PC loads our copy wearing it each time our character is sent: the "it came off" to say again after that,
// if `off` (what was last told as off us, 0 = nothing) is still the thing that loaded with us.
inline std::optional<std::vector<uint8_t>> still_off(uint32_t off, uint32_t player, uint32_t body) {
    if (off != body) return std::nullopt;
    const uint32_t keys[2] = {body, player};
    return dock(kOpDetach, {reinterpret_cast<const uint8_t*>(keys), sizeof keys}, player, body, player, body);
}

}  // namespace cdmp::bag
