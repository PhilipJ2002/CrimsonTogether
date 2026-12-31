#include "mod/net/subtitle_share.h"

#include <windows.h>

#include <deque>
#include <mutex>
#include <utility>

#include <safetyhook.hpp>

#include "common/clock.h"
#include "common/subtitle.h"
#include "mod/game/hook_head.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"

namespace cdmp::net {
namespace {
namespace off = game::build_4090;

constexpr size_t kMaxQueued = 8;
constexpr uint32_t kStaleMs = 5000;   // waited this long (apart, no link): the talk has moved on
constexpr int kLinesLogged = 200;     // a session's first ones: what the hook gets has not been seen yet

SafetyHookMid g_hook;
uintptr_t g_base = 0;
std::mutex g_mutex;  // the two below: the game's UI thread and the network thread
std::deque<std::pair<std::vector<uint8_t>, uint32_t>> g_out;
subtitle::Recent g_recent;

// The text of the game's string at `member` (offsets.h: kShowSubtitle), "" when it cannot be read.
std::string game_string(uintptr_t member) {
    const auto head = game::read_ptr(member);
    const auto chars = head ? game::read_ptr(*head) : std::nullopt;
    if (!chars) return {};
    // Raw text has its markup: room for more than what is left of it.
    constexpr size_t kMaxRaw = 2048;
    const int32_t len = game::read<int32_t>(*head + 8).value_or(0);  // -1: not counted yet
    std::string out;
    if (len > 0) {
        out.resize(std::min(static_cast<size_t>(len), kMaxRaw));
        if (!game::safe_read(*chars, out.data(), out.size())) return {};
    } else {
        for (char c = 0; len < 0 && out.size() < kMaxRaw && game::safe_read(*chars + out.size(), &c, 1) && c;) out += c;
    }
    return out;
}

// The game's UI thread, as the control takes the next line off its queue: rcx the control, rdx the line.
void on_show(safetyhook::Context& ctx) {
    static int logged = 0;  // this thread only
    if (!game::has_vtable(ctx.rcx, g_base + off::kVtSubtitleControl)) {
        static bool told = false;
        if (!std::exchange(told, true)) log::warn("Subtitles: the control is not the one we know; its lines are left");
        return;
    }
    const std::string first = game_string(ctx.rdx), second = game_string(ctx.rdx + 8);
    const subtitle::Line line{subtitle::clean(first, subtitle::kMaxWho), subtitle::clean(second, subtitle::kMaxText)};
    if (logged < kLinesLogged) {
        ++logged;
        log::info("Subtitles: our game writes [{}] [{}] (as the game has them: {} and {} bytes)", line.who, line.text,
                  first.size(), second.size());
    }
    if (line.who.empty() && line.text.empty()) return;
    const uint32_t now = now_ms();
    std::lock_guard lock(g_mutex);
    g_recent.add(line, now);
    g_out.emplace_back(subtitle::encode(line), now);
    if (g_out.size() > kMaxQueued) g_out.pop_front();
}

}  // namespace

bool subtitles_install() {
    if (g_hook) return true;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    bool other_mod = false;
    const std::string why =
        base == off::kImageBase
            ? game::head_usable(base + off::kShowSubtitle, off::kShowSubtitleHead, sizeof off::kShowSubtitleHead, &other_mod)
            : std::string("other image base");
    if (!why.empty()) {
        log::warn("Subtitles: the game's function is not recognised ({}); none are shared", why);
        return false;
    }
    g_base = base;
    g_hook = safetyhook::create_mid(reinterpret_cast<void*>(base + off::kShowSubtitle), on_show);
    log::info("Subtitles: hook {}{}", g_hook ? "installed" : "FAILED to install",
              other_mod ? " (on top of another mod's)" : "");
    return static_cast<bool>(g_hook);
}

std::optional<std::vector<uint8_t>> subtitles_take_outgoing() {
    const uint32_t now = now_ms();
    std::lock_guard lock(g_mutex);
    while (!g_out.empty()) {
        auto [bytes, at] = std::move(g_out.front());
        g_out.pop_front();
        if (now - at < kStaleMs) return std::move(bytes);
        static int late = 0;  // the network thread only
        if (late < kLinesLogged) {
            ++late;
            log::info("Subtitles: a line of ours waited {} ms (not together); not sent", now - at);
        }
    }
    return std::nullopt;
}

std::optional<std::string> subtitles_on_message(const std::vector<uint8_t>& bytes, uint32_t now_ms,
                                                const std::string& not_here) {
    const auto line = subtitle::decode(bytes);
    const std::string text = line ? subtitle::shown(*line) : std::string();
    std::string why = !line ? "not a line" : !g_hook ? "off or no hook here" : not_here;
    if (why.empty()) {
        std::lock_guard lock(g_mutex);
        // shortcut: one that reaches us before our own game writes it is shown twice; hold theirs a moment if that shows.
        if (g_recent.has(*line, now_ms)) why = "our game wrote the same";
    }
    static int logged = 0;  // the network thread only
    if (logged < kLinesLogged) {
        ++logged;
        if (why.empty()) log::info("Subtitles: showing theirs: {}", text);
        else log::info("Subtitles: theirs not shown ({}): {}", why, text);
    }
    if (!why.empty()) return std::nullopt;
    return text;
}

}  // namespace cdmp::net
