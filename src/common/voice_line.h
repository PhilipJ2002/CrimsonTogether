#pragma once
// [coop] share_voice: the voice of a conversation line the other player's game speaks is played here too, as
// sound only, when both have the switch on. The one who listens asks (every kWantEveryMs); the other then tells
// which sound event its game posted, with which voice file and where the speaker stands; it sounds from there.
// The game's side: mod/net/subtitle_share.h.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/protocol.h"  // Vec3

namespace cdmp::voice_line {

inline constexpr size_t kMaxName = 127;
inline constexpr uint32_t kWantEveryMs = 15000;  // the listener's wish is told this often
inline constexpr uint32_t kWantMs = 45000;       // and holds this long after the last one
inline constexpr uint32_t kMinGapMs = 250;       // theirs are taken no faster than this: a talk is much slower
inline constexpr float kEarshot = 60.0f;         // shortcut: a fixed reach; make it a setting if talks get missed

// [coop] share_mouth (mod/net/talk_mouth.h): the mouth that goes with their line, one at a time.
inline constexpr float kMouthReach = 1.0f;        // the speaker here is this close to the spot they sent
inline constexpr uint32_t kMouthStartMs = 1000;   // one asked longer ago than this is not opened any more
inline constexpr uint32_t kMouthMaxMs = 20000;    // and none stays open longer, should the sound's end go untold

struct Mouth {
    uint32_t seq = 0, key = 0, since_ms = 0;  // which line (rising, 0: none), whose mouth, since when
};
struct MouthStep {
    bool close, open;
};
// Once a frame: `asked` is the last line posted, `open` the one whose mouth is moving, `tried` the last one opened or
// found unfit, `ended` the highest line whose sound is over.
inline MouthStep mouth_step(const Mouth& asked, const Mouth& open, uint32_t tried, uint32_t ended, uint32_t now_ms) {
    const bool close =
        open.seq && (ended >= open.seq || asked.seq != open.seq || now_ms - open.since_ms >= kMouthMaxMs);
    const bool fresh =
        asked.seq && asked.seq != tried && ended < asked.seq && now_ms - asked.since_ms < kMouthStartMs;
    return {close, fresh};
}

struct Line {
    uint32_t event = 0;  // Wwise's id of the sound event (PostEvent's), the same in every copy of one game build
    std::string name;    // the voice file without ".wem"
    std::optional<proto::Vec3> from{};  // where the speaker stands in the world, when the sender knows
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

// u8 0: "send me your voice lines". u8 1 | u32 event | u8 n | n bytes [| f32 x, y, z: the speaker's spot]: one of
// them. Without a spot it is 0.7.0's message; builds up to that one drop the longer one (without_spot).
inline std::vector<uint8_t> encode_want() { return {0}; }
inline bool is_want(const std::vector<uint8_t>& b) { return b.size() == 1 && b[0] == 0; }

inline std::vector<uint8_t> encode(const Line& line) {
    std::vector<uint8_t> b{1};
    const auto put = [&b](uint32_t v) {
        for (int i = 0; i < 32; i += 8) b.push_back(static_cast<uint8_t>(v >> i));
    };
    put(line.event);
    const size_t n = std::min(line.name.size(), kMaxName);
    b.push_back(static_cast<uint8_t>(n));
    b.insert(b.end(), line.name.begin(), line.name.begin() + n);
    if (line.from) {
        for (const float v : {line.from->x, line.from->y, line.from->z}) put(std::bit_cast<uint32_t>(v));
    }
    return b;
}

inline std::optional<Line> decode(const std::vector<uint8_t>& b) {
    if (b.size() < 6 || b[0] != 1) return std::nullopt;
    const size_t end = 6 + size_t{b[5]};  // of the name
    if (b.size() != end && b.size() != end + 12) return std::nullopt;
    const auto get = [&b](size_t at) {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= uint32_t{b[at + i]} << (8 * i);
        return v;
    };
    Line line;
    line.event = get(1);
    line.name.assign(b.begin() + 6, b.begin() + end);
    if (!line.event || !name_ok(line.name)) return std::nullopt;
    if (b.size() > end) {
        const proto::Vec3 at{std::bit_cast<float>(get(end)), std::bit_cast<float>(get(end + 4)),
                             std::bit_cast<float>(get(end + 8))};
        if (!std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z)) return std::nullopt;
        line.from = at;
    }
    return line;
}

// For a peer of another mod build, which may not read a spot: a line goes without it, anything else as it is.
inline std::vector<uint8_t> without_spot(const std::vector<uint8_t>& b) {
    auto line = decode(b);
    if (!line || !line->from) return b;
    line->from.reset();
    return encode(*line);
}

// Where a voice from `from` sounds in the sound engine's own coordinates, which need not be the world's: as far from
// our own character's sound object (`ours`) as the speaker is from our character (`us`). nullopt, in doubt: out of
// earshot, or the listener (our camera) is nowhere near `ours`, so that is not where the engine has us.
inline std::optional<std::array<double, 3>> spot(const proto::Vec3& from, const proto::Vec3& us,
                                                 const std::array<double, 3>& ours,
                                                 const std::array<double, 3>& listener) {
    constexpr double kCameraReach = 30.0;
    const double x = double{from.x} - us.x, y = double{from.y} - us.y, z = double{from.z} - us.z;
    // Asked this way round, a NaN is doubt too.
    if (!(std::hypot(x, y, z) <= kEarshot)) return std::nullopt;
    if (!(std::hypot(listener[0] - ours[0], listener[1] - ours[1], listener[2] - ours[2]) <= kCameraReach)) {
        return std::nullopt;
    }
    return std::array<double, 3>{ours[0] + x, ours[1] + y, ours[2] + z};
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
    struct Named {
        std::string name;
        uint32_t at = 0;
        std::optional<proto::Vec3> from;
    };
    std::deque<Named> names;
    void add(const std::string& name, uint32_t now_ms, const std::optional<proto::Vec3>& from = {}) {
        names.push_back({name, now_ms, from});
        if (names.size() > kMax) names.pop_front();
    }
    // Whether it was named within window_ms; take: and forget that one. from: where it was added as spoken.
    bool has(const std::string& name, uint32_t now_ms, uint32_t window_ms, bool take = false,
             std::optional<proto::Vec3>* from = nullptr) {
        const auto it = std::find_if(names.begin(), names.end(), [&](const auto& n) {
            return n.name == name && now_ms - n.at < window_ms;
        });
        if (it == names.end()) return false;
        if (from) *from = it->from;
        if (take) names.erase(it);
        return true;
    }
};

}  // namespace cdmp::voice_line
