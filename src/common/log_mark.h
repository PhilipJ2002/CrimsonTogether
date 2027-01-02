#pragma once
// The numbered mark that both players' logs get, to line them up and compare what each game saw: Ctrl+F12, or the
// View button of a controller (Share, Create) held. It goes to the other player as a quick chat message
// (quick_chat.h) of a kind of its own, which older builds acknowledge and drop: no protocol bump.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace cdmp::log_mark {

inline constexpr uint8_t kChatKind = 4;         // the first kind quick_chat.h does not know
inline constexpr size_t kSize = 14;             // as quick_chat::kSize
inline constexpr uint32_t kPadHoldMs = 1000;    // a short press is the game's, no mark
inline constexpr uint32_t kMaxNumber = 999999;  // what comes from the network
inline constexpr uint32_t kDayMs = 86400000;

struct Msg {
    uint32_t number = 0;
    uint32_t time_ms = 0;  // the maker's time of day
};

// u8 kind | u8 0 | u32 number | u32 time of day, ms | u32 0
inline std::vector<uint8_t> encode(const Msg& m) {
    std::vector<uint8_t> b(kSize, 0);
    b[0] = kChatKind;
    std::memcpy(b.data() + 2, &m.number, 4);
    std::memcpy(b.data() + 6, &m.time_ms, 4);
    return b;
}
inline std::optional<Msg> decode(const std::vector<uint8_t>& b) {
    if (b.size() != kSize || b[0] != kChatKind) return std::nullopt;
    Msg m;
    std::memcpy(&m.number, b.data() + 2, 4);
    std::memcpy(&m.time_ms, b.data() + 6, 4);
    if (m.number == 0 || m.number > kMaxNumber || m.time_ms >= kDayMs) return std::nullopt;
    return m;
}

// "14:02:07.512"
inline std::string clock_text(uint32_t time_ms) {
    char text[16];
    std::snprintf(text, sizeof text, "%02u:%02u:%02u.%03u", time_ms / 3600000 % 24, time_ms / 60000 % 60,
                  time_ms / 1000 % 60, time_ms % 1000);
    return text;
}

// Does this tick make a mark? The keys at once, the pad button once it was held kPadHoldMs, once until let go.
struct Press {
    bool keys_were = false, button_were = false, button_done = false;
    uint32_t held_ms = 0, last_ms = 0;
    bool step(bool keys, bool button, uint32_t now_ms) {
        const uint32_t dt = now_ms - last_ms;
        last_ms = now_ms;
        bool mark = keys && !keys_were;
        keys_were = keys;
        if (!button) {
            held_ms = 0;
            button_done = false;
        } else if (button_were && !button_done) {
            held_ms += dt > 200 ? 200 : dt;  // a hitch does not count as holding
            if (held_ms >= kPadHoldMs) button_done = mark = true;
        }
        button_were = button;
        return mark;
    }
};

}  // namespace cdmp::log_mark
