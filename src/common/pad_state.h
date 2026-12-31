#pragma once
// What the reports of a controller say, as far as the mod cares: is the revive button down, is the log mark button
// down (log_mark.h), and does the player have this pad in hand. mod/input/pad.cpp reads the devices.
//
// The revive button is the lowest of the four: A on Xbox pads, cross on PlayStation pads. As far as we know
// it is "run" in the standard layout, which does nothing while the stick is at rest, and the usual button to
// interact (the exe's default name is "InteractionA", 0x14022845B); dodge would take the character away from
// the friend, and the shoulder buttons strike. Not proven: the game keeps its bindings in ui/inputmap.xml
// inside its archives, and the player can change them.
//
// A log mark is View/Back held (Share on a DualShock 4, Create on a DualSense). Not both sticks: that is the game's
// Focus. A short press of View is the game's camera zoom (nothing known for Share/Create), so on an Xbox pad the
// maker's view steps once. From public control guides, not tried in the game.

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string_view>

namespace cdmp::pad {

enum class Device : uint8_t { Keyboard, Xbox, PlayStation };

struct Reading {
    bool revive = false;  // the revive button is down
    bool used = false;    // any button down, or a stick away from its rest
    bool mark = false;    // the log mark button is down (View/Back, Share, Create)
};

enum class Sony : uint8_t { None, DualShock4, DualSense };

// The PlayStation pad a HID device path in lower case names, by USB (vid_054c&pid_0ce6) or by Bluetooth
// (vid&0002054c_pid&0ce6).
inline Sony sony_pad(std::wstring_view path) {
    for (const std::wstring_view id : {std::wstring_view(L"vid_054c&pid_"), std::wstring_view(L"vid&0002054c_pid&")}) {
        const size_t at = path.find(id);
        if (at == path.npos) continue;
        const auto pid = path.substr(at + id.size(), 4);
        if (pid == L"0ce6" || pid == L"0df2") return Sony::DualSense;  // the normal one, the Edge
        if (pid == L"05c4" || pid == L"09cc") return Sony::DualShock4;
    }
    return Sony::None;
}

// One input report, r[0] = its number. Nothing for a report that carries no buttons.
inline std::optional<Reading> sony_report(Sony pad, std::span<const uint8_t> r) {
    if (r.empty()) return std::nullopt;
    size_t sticks = 0, buttons = 0;  // where the 4 stick bytes and the 2 button bytes start
    if (r[0] == 0x01) {
        // By Bluetooth a DualSense sends the short layout of the DualShock 4 until a program asks for more;
        // Windows then hands it over in the 78 bytes of its longest report.
        const bool brief = pad == Sony::DualShock4 || r.size() == 10 || r.size() == 78;
        sticks = 1, buttons = brief ? 5 : 8;
    } else if (pad == Sony::DualSense && r[0] == 0x31) {
        sticks = 2, buttons = 9;
    } else if (pad == Sony::DualShock4 && r[0] >= 0x11 && r[0] <= 0x19 && r.size() > 1 && (r[1] & 0x80)) {
        sticks = 3, buttons = 7;  // without that bit it is sound only
    } else {
        return std::nullopt;
    }
    if (r.size() < buttons + 2) return std::nullopt;
    Reading out;
    out.revive = (r[buttons] & 0x20) != 0;
    out.mark = (r[buttons + 1] & 0x10) != 0;  // Share, Create
    // The low half of the first byte is the D-pad, 8 = at rest.
    out.used = (r[buttons] & 0xF0) || (r[buttons] & 0x0F) != 8 || r[buttons + 1];
    for (size_t i = 0; i < 4; ++i) out.used |= r[sticks + i] < 88 || r[sticks + i] > 168;
    return out;
}

// What the player used last. A PlayStation pad wins over an Xbox pad: Steam Input shows the same pad as both.
inline Device last_used(Device before, bool keys, bool xbox, bool sony) {
    return sony ? Device::PlayStation : xbox ? Device::Xbox : keys ? Device::Keyboard : before;
}

}  // namespace cdmp::pad
