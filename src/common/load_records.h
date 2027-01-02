#pragma once
// The records inside an ActorLoadDataAck payload of a user (the player, a mount, a pet), and the pet's load
// made into the other player's copy of it ([coop] show_pet). Here so the unit tests reach it.

#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "common/keys.h"

namespace cdmp::net::load_records {

// The copy's keys (remote_puppet.cpp): the other player's copy is 0x9010F001 / 0xA010F001.
inline constexpr uint32_t kCopyUser = 0x9010F001;
inline constexpr uint32_t kCopyPlayer = 0xA010F001;
inline constexpr uint32_t kPetCopy = 0xB010F004;
inline constexpr uint32_t kPetCopyParty = 0xB010F005;  // the other member of the sender's party list, if any
inline constexpr uint8_t kTypePet = 6;                 // record type ("Brown Dog", botin-invitado.md)

// Record: u16 len | u8 type | u32 key | u32 owner | u8 index in the owner's child container | ...
struct RecordHead {
    uint8_t type;
    uint32_t key, owner;
    uint8_t index;
};

inline std::optional<std::vector<RecordHead>> record_chain(const std::vector<uint8_t>& v) {
    std::vector<RecordHead> out;
    size_t at = 0;
    while (at + 2 <= v.size()) {
        uint16_t len;
        std::memcpy(&len, v.data() + at, 2);
        at += 2;
        if (len < 5 || at + len > v.size() || out.size() >= 8) return std::nullopt;
        RecordHead h{v[at], 0, 0, 0xFF};
        std::memcpy(&h.key, v.data() + at + 1, 4);
        if (len >= 10) {
            std::memcpy(&h.owner, v.data() + at + 5, 4);
            h.index = v[at + 9];
        }
        out.push_back(h);
        at += len;
    }
    if (at != v.size()) return std::nullopt;
    return out;
}

// Which character a user's player load is of: the u32 at +0x16 of the second record; 0 if it has none. shortcut: the
// offset is inferred from an NPC load's layout; the "Trace characters" lines show whether it differs by character.
inline uint32_t character_key(const std::vector<uint8_t>& v) {
    const auto chain = record_chain(v);
    if (!chain || chain->size() < 2) return 0;
    uint16_t first, second;
    std::memcpy(&first, v.data(), 2);
    std::memcpy(&second, v.data() + 2 + first, 2);
    if (second < 0x16 + 4) return 0;
    uint32_t key;
    std::memcpy(&key, v.data() + 2 + first + 2 + 0x16, 4);
    return key;
}

inline int replace_u32(std::vector<uint8_t>& v, uint32_t from, uint32_t to) {
    int n = 0;
    for (size_t i = 0; i + 4 <= v.size(); ++i) {
        if (std::memcmp(v.data() + i, &from, 4) == 0) {
            std::memcpy(v.data() + i, &to, 4);
            ++n;
            i += 3;
        }
    }
    return n;
}

// [coop] other_characters: a character other than the first sits in another slot of its user (seen: index 5), so
// this puts the copy's player record in slot 0, where the Kliff copy that works sits. Returns the slot it was in;
// -1, and `user` untouched, when this is not [user record][player record in a slot under 100].
// shortcut: never seen in the game, and keeping the sender's slot was not tried either.
inline int player_to_first_slot(std::vector<uint8_t>& user) {
    const auto chain = record_chain(user);
    if (!chain || chain->size() != 2 || (*chain)[0].type != 0 || (*chain)[1].type != 1 || (*chain)[1].index >= 100) {
        return -1;  // a record too short to have the byte reads as index 0xFF
    }
    uint16_t first;
    std::memcpy(&first, user.data(), 2);
    user[first + 13] = 0;  // u16 len | user record | u16 len | u8 type, u32 key, u32 owner, u8 index
    return (*chain)[1].index;
}

// Turns the sender's own pet load into the copy's, standing at `to`: empty when it did, else why not (and then
// `load` must not be used). Only [user][pet of that user] that names no other actor gets through: what a pet
// load holds was never looked at byte by byte, so anything else is refused and said in the log.
inline std::string make_pet_copy(std::vector<uint8_t>& load, uint32_t user, uint32_t player, uint32_t pet,
                                 const float to[3]) {
    if (load.size() < 256 || load.size() > 0xFFFF) return "not the size of a load";
    if (!keys::is_class(user, keys::kClassUser) || !keys::is_class(player, keys::kClassPlayer) ||
        !keys::is_game_world_key(pet)) {
        return "impossible keys";
    }
    replace_u32(load, user, kCopyUser);
    replace_u32(load, player, kCopyPlayer);
    replace_u32(load, pet, kPetCopy);
    // Party list, as in the horse's load: | player | other member | pet |.
    for (size_t i = 0; i + 12 <= load.size(); ++i) {
        uint32_t a, b, c;
        std::memcpy(&a, load.data() + i, 4);
        std::memcpy(&b, load.data() + i + 4, 4);
        std::memcpy(&c, load.data() + i + 8, 4);
        if (a == kCopyPlayer && c == kPetCopy && keys::is_game_world_key(b)) {
            std::memcpy(load.data() + i + 4, &kPetCopyParty, 4);
        }
    }
    const auto chain = record_chain(load);
    if (!chain || chain->size() != 2) return "not two records";
    const RecordHead &u = (*chain)[0], &p = (*chain)[1];
    // Slot 0 of a user's children is the player; the game has 100 slots.
    if (u.type != 0 || u.key != kCopyUser || p.type != kTypePet || p.key != kPetCopy || p.owner != kCopyUser ||
        p.index == 0 || p.index >= 100) {
        return "not a plain pet load";
    }
    std::string others;
    int n = 0;
    for (size_t i = 0; i + 4 <= load.size() && n < 6; ++i) {
        uint32_t k;
        std::memcpy(&k, load.data() + i, 4);
        if (keys::is_game_key(k)) others += std::format("{}0x{:08X} at +0x{:X}", n++ ? ", " : "names other actors: ", k, i);
    }
    if (n) return others;
    // The last Transform: position, 16 bytes of rotation, then scale (1,1,1) and an all-FF parent.
    static constexpr uint8_t kMarker[20] = {0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x80, 0x3F, 0x00, 0x00,
                                            0x80, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    for (size_t i = load.size() - sizeof kMarker; i > 28; --i) {
        if (std::memcmp(load.data() + i, kMarker, sizeof kMarker) != 0) continue;
        float old[3];
        std::memcpy(old, load.data() + i - 28, sizeof old);
        // All zero would rewrite every run of 12 zero bytes.
        if (!std::isfinite(old[0]) || !std::isfinite(old[1]) || !std::isfinite(old[2]) ||
            (old[0] == 0 && old[1] == 0 && old[2] == 0)) {
            return "no place in it";
        }
        uint8_t was[12];
        std::memcpy(was, old, sizeof was);
        for (size_t at = 0; at + 12 <= load.size(); ++at) {
            if (std::memcmp(load.data() + at, was, 12) != 0) continue;
            std::memcpy(load.data() + at, to, 12);
            at += 11;
        }
        return {};
    }
    return "no Transform marker";
}

}  // namespace cdmp::net::load_records
