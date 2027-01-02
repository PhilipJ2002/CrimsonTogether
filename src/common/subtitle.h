#pragma once
// [coop] share_subtitles: a line our game writes under a conversation is shown on the other player's screen too, so
// what they talk about with people can be read (nothing carries the voice). Only text: it goes to their overlay and
// never into their game, and no quest of theirs moves.
// Wire (RelKind::Subtitle): u8 n | n bytes | u16 m | m bytes, UTF-8. The two strings are the game's own two of a line
// (who speaks and what, as the control gets them); either may be empty, not both.
// Pure logic, unit-tested.

#include <algorithm>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cdmp::subtitle {

inline constexpr size_t kMaxWho = 96, kMaxText = 600;
inline constexpr uint32_t kOwnMs = 60000;  // theirs is not shown if our own game wrote the same this recently

struct Line {
    std::string who, text;
    bool operator==(const Line&) const = default;
};

// Fit for the overlay, from the game or from the network: valid UTF-8 of at most `max` bytes, without markup
// ("<...>") or control characters, spaces in a row as one, and the typographer's marks as the plain ones.
inline std::string clean(std::string_view raw, size_t max) {
    std::string out;
    bool space = false;
    for (size_t i = 0; i < raw.size();) {
        const auto first = static_cast<uint8_t>(raw[i]);
        const size_t len = first < 0x80 ? 1 : (first >> 5) == 6 ? 2 : (first >> 4) == 14 ? 3 : (first >> 3) == 30 ? 4 : 0;
        uint32_t cp = len == 1 ? first : first & (0x7Fu >> len);
        bool good = len && i + len <= raw.size();
        for (size_t k = 1; good && k < len; ++k) {
            const auto c = static_cast<uint8_t>(raw[i + k]);
            good = (c & 0xC0) == 0x80;
            cp = cp << 6 | (c & 0x3F);
        }
        static constexpr uint32_t kLeast[] = {0, 0, 0x80, 0x800, 0x10000};  // shorter would do: not UTF-8
        if (!good || cp < kLeast[len] || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) {
            ++i;
            continue;
        }
        std::string_view put = raw.substr(i, len);
        i += len;
        if (cp == '<') {
            if (const size_t end = raw.find('>', i); end != std::string_view::npos) {
                i = end + 1;
                put = " ";
                cp = ' ';
            }
        }
        if (cp <= ' ' || (cp >= 0x7F && cp <= 0xA0)) {
            space = !out.empty();
            continue;
        }
        if (cp == 0x2018 || cp == 0x2019) put = "'";
        if (cp == 0x201C || cp == 0x201D) put = "\"";
        if (cp == 0x2013 || cp == 0x2014) put = "-";
        if (cp == 0x2026) put = "...";
        if (out.size() + (space ? 1 : 0) + put.size() > max) break;
        if (space) out += ' ';
        space = false;
        out += put;
    }
    return out;
}

inline std::vector<uint8_t> encode(const Line& line) {
    const std::string who = clean(line.who, kMaxWho), text = clean(line.text, kMaxText);
    std::vector<uint8_t> b;
    b.push_back(static_cast<uint8_t>(who.size()));
    b.insert(b.end(), who.begin(), who.end());
    b.push_back(static_cast<uint8_t>(text.size()));
    b.push_back(static_cast<uint8_t>(text.size() >> 8));
    b.insert(b.end(), text.begin(), text.end());
    return b;
}

// Their bytes: the lengths must add up exactly, and what is in them is cleaned again.
inline std::optional<Line> decode(const std::vector<uint8_t>& b) {
    if (b.size() < 3) return std::nullopt;
    const size_t n = b[0];
    if (n > kMaxWho || b.size() < 3 + n) return std::nullopt;
    const size_t m = b[1 + n] | size_t{b[2 + n]} << 8;
    if (m > kMaxText || b.size() != 3 + n + m) return std::nullopt;
    const std::string_view all(reinterpret_cast<const char*>(b.data()), b.size());
    Line line{clean(all.substr(1, n), kMaxWho), clean(all.substr(3 + n, m), kMaxText)};
    if (line.who.empty() && line.text.empty()) return std::nullopt;
    return line;
}

inline std::string shown(const Line& line) {
    if (line.who.empty() || line.text.empty()) return line.who + line.text;
    return line.who + ": " + line.text;
}

// Long enough to read it.
inline uint32_t banner_ms(std::string_view shown_line) {
    return static_cast<uint32_t>(std::clamp<size_t>(2000 + 60 * shown_line.size(), 4000, 15000));
}

// The lines our own game wrote a short while ago: both may be in the same conversation or scene.
struct Recent {
    static constexpr size_t kMax = 32;
    std::deque<std::pair<Line, uint32_t>> lines;
    void add(const Line& line, uint32_t now_ms) {
        lines.emplace_back(line, now_ms);
        if (lines.size() > kMax) lines.pop_front();
    }
    bool has(const Line& line, uint32_t now_ms) const {
        return std::any_of(lines.begin(), lines.end(),
                           [&](const auto& l) { return l.first == line && now_ms - l.second < kOwnMs; });
    }
};

}  // namespace cdmp::subtitle
