#pragma once
// Guarded reads of a server inventory, build 4090 ([coop] gift_log, item_gift.cpp).
// Unit-tested on memory of our own.

#include <algorithm>
#include <cstdint>
#include <optional>

#include "mod/game/safe_memory.h"

namespace cdmp::game {

// A bag's number in an inventory, from its key: `kinds` = the game's table for that, read as the remove core
// does (0x2FD5EB0): +0x58 u32 buckets, +0x68 -> 0x100 B each {u32 n, u32, n x {u32 key, u32 record}},
// +0x70 -> pointers to records {+4 u16 key, +6 u16 number}.
inline std::optional<uint16_t> bag_number(uintptr_t kinds, uint16_t key) {
    const auto buckets = read_ptr(kinds + 0x68), records = read_ptr(kinds + 0x70);
    const auto mod = read<uint32_t>(kinds + 0x58);
    if (!buckets || !records || !mod || !*mod) return std::nullopt;
    const uintptr_t bucket = *buckets + uintptr_t{key % *mod} * 0x100;
    const uint32_t n = std::min(read<uint32_t>(bucket).value_or(0), 31u);  // as many as fit
    for (uint32_t i = 0; i < n; ++i) {
        if (read<uint32_t>(bucket + 8 + i * 8) != uint32_t{key}) continue;
        const auto at = read<uint32_t>(bucket + 0xC + i * 8);
        const auto record = at ? read_ptr(*records + uintptr_t{*at} * 8) : std::nullopt;
        if (record && read<uint16_t>(*record + 4) == key) return read<uint16_t>(*record + 6);
    }
    return std::nullopt;
}

// The item in a slot of bag `number`, as the game's slot read finds it (0x245DC70): inventory +0x18 -> bag
// pointers, +0x20 u32 how many; a bag: +0 -> items of 0xC8 B, +8 u16 slots, +0x10 u16 number.
inline std::optional<uintptr_t> item_at(uintptr_t inventory, uint16_t number, uint16_t slot) {
    const auto bags = read_ptr(inventory + 0x18);
    const uint32_t n = std::min(read<uint32_t>(inventory + 0x20).value_or(0), 256u);
    if (number == 0xFFFF || !bags) return std::nullopt;
    for (uint32_t i = 0; i < n; ++i) {
        const auto bag = read_ptr(*bags + i * 8);
        if (!bag || read<uint16_t>(*bag + 0x10) != number) continue;
        const auto items = read_ptr(*bag);
        const auto slots = read<uint16_t>(*bag + 8);
        if (!items || !slots || slot >= *slots) return std::nullopt;
        return *items + uintptr_t{slot} * 0xC8;
    }
    return std::nullopt;
}

}  // namespace cdmp::game
