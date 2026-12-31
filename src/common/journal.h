#pragma once
// Trace quests (story_share.cpp): the game's journal lists, read to log what each game holds and what changes. Only
// the key of an entry is understood; its other bytes go to the log as they are. Layouts of 1.0.0.4090, read from the
// exe's parsers. Pure logic, unit-tested.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace cdmp::journal {

// u8 part (4 = the whole list, 1..3 a part of it) | u32 player | ... up to `head` | n x {u32 key, ... `entry` bytes}
struct List {
    const char* name;
    uint16_t op;
    size_t head, entry;
};
inline constexpr List kLists[] = {
    {"missions", 3089, 7, 55},   // UpdateMissionListAck
    {"quests", 2428, 7, 34},     // UpdateQuestListAck
    {"objectives", 2321, 5, 44},  // SubMissionProgressListAck
};

class Seen {
public:
    // The entries of this message that are new or changed, each as " key:bytes" (trailing zeros cut), `per_line` to a
    // line. nullopt: not laid out as we know it.
    std::optional<std::vector<std::string>> changed(const List& list, std::span<const uint8_t> p, size_t per_line = 20) {
        if (p.size() < list.head || (p.size() - list.head) % list.entry || p[0] < 1 || p[0] > 4) return std::nullopt;
        std::vector<std::string> lines;
        size_t n = 0;
        for (size_t at = list.head; at < p.size(); at += list.entry) {
            uint32_t key;
            std::memcpy(&key, p.data() + at, 4);
            std::vector<uint8_t> rest(p.begin() + at + 4, p.begin() + at + list.entry);
            auto [it, added] = entries_.try_emplace({list.op, key});
            if (!added && it->second == rest) continue;
            it->second = rest;
            if (n++ % per_line == 0) lines.emplace_back();
            while (!rest.empty() && !rest.back()) rest.pop_back();
            lines.back() += std::format(" {:X}:", key);
            for (const uint8_t b : rest) lines.back() += std::format("{:02X}", b);
        }
        return lines;
    }
    void clear() { entries_.clear(); }  // another save

private:
    std::map<std::pair<uint16_t, uint32_t>, std::vector<uint8_t>> entries_;
};

}  // namespace cdmp::journal
