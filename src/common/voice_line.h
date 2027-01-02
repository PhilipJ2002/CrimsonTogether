#pragma once
// [coop] share_voice: the voice of a conversation line the other player's game speaks is played here too, as
// sound only, when both have the switch on. The one who listens asks (every kWantEveryMs); the other then tells
// which sound event its game posted and with which voice file. The game's side: mod/net/subtitle_share.h.

#include <algorithm>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cdmp::voice_line {

inline constexpr size_t kMaxName = 127;
inline constexpr uint32_t kWantEveryMs = 15000;  // the listener's wish is told this often
inline constexpr uint32_t kWantMs = 45000;       // and holds this long after the last one
inline constexpr uint32_t kMinGapMs = 250;       // theirs are taken no faster than this: a talk is much slower

struct Line {
    uint32_t event = 0;  // Wwise's id of the sound event (PostEvent's), the same in every copy of one game build
    std::string name;    // the voice file without ".wem"
};

// A plain file name: it goes into a path the other game opens.
inline bool name_ok(std::string_view n) {
    if (n.empty() || n.size() > kMaxName || n.front() == '.' || n.front() == ' ' || n.back() == ' ') return false;
    if (n.find("..") != std::string_view::npos) return false;
    return std::all_of(n.begin(), n.end(), [](char c) {
        return c >= 0x20 && c < 0x7F && std::string_view("\\/:*?\"<>|").find(c) == std::string_view::npos;
    });
}

// The name in a posted voice file "<name>.wem", "" for any other file.
inline std::string stem(std::wstring_view file) {
    if (file.size() < 5 || file.substr(file.size() - 4) != L".wem") return {};
    std::string out;
    for (const wchar_t c : file.substr(0, file.size() - 4)) {
        if (c < 0x20 || c >= 0x7F) return {};
        out += static_cast<char>(c);
    }
    return name_ok(out) ? out : std::string();
}

// u8 0: "send me your voice lines". u8 1 | u32 event | u8 n | n bytes: one of them.
inline std::vector<uint8_t> encode_want() { return {0}; }
inline bool is_want(const std::vector<uint8_t>& b) { return b.size() == 1 && b[0] == 0; }

inline std::vector<uint8_t> encode(const Line& line) {
    std::vector<uint8_t> b{1};
    for (int i = 0; i < 32; i += 8) b.push_back(static_cast<uint8_t>(line.event >> i));
    const size_t n = std::min(line.name.size(), kMaxName);
    b.push_back(static_cast<uint8_t>(n));
    b.insert(b.end(), line.name.begin(), line.name.begin() + n);
    return b;
}

inline std::optional<Line> decode(const std::vector<uint8_t>& b) {
    if (b.size() < 6 || b[0] != 1 || b.size() != 6 + size_t{b[5]}) return std::nullopt;
    Line line;
    for (int i = 0; i < 4; ++i) line.event |= uint32_t{b[1 + i]} << (8 * i);
    line.name.assign(b.begin() + 6, b.end());
    if (!line.event || !name_ok(line.name)) return std::nullopt;
    return line;
}

// The key of the one of our own game's `count` voice events at(i) (0: none there), or of what the game posts
// instead(key) of one, that Wwise knows as `event`; 0: none. Theirs is posted only then: any other id could start
// music or stop sounds. A key is the game's own hash of the event's name, never Wwise's id: id(key) gives that.
template <class At, class Id, class Instead>
uint32_t voice_key(uint32_t event, size_t count, At at, Id id, Instead instead) {
    for (size_t i = 0; event && i < count; ++i) {
        const uint32_t key = at(i);
        if (!key) continue;
        if (id(key) == event) return key;
        const uint32_t other = instead(key);
        if (other && id(other) == event) return other;
    }
    return 0;
}

// Voice files named a short while ago.
struct Names {
    static constexpr size_t kMax = 16;
    std::deque<std::pair<std::string, uint32_t>> names;
    void add(const std::string& name, uint32_t now_ms) {
        names.emplace_back(name, now_ms);
        if (names.size() > kMax) names.pop_front();
    }
    // Whether it was named within window_ms; take: and forget that one.
    bool has(const std::string& name, uint32_t now_ms, uint32_t window_ms, bool take = false) {
        const auto it = std::find_if(names.begin(), names.end(), [&](const auto& n) {
            return n.first == name && now_ms - n.second < window_ms;
        });
        if (it == names.end()) return false;
        if (take) names.erase(it);
        return true;
    }
};

}  // namespace cdmp::voice_line
