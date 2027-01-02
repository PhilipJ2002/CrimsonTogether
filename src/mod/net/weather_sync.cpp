#include "mod/net/weather_sync.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <string>

#include <safetyhook.hpp>

#include "common/weather_state.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/boss_share.h"
#include "mod/net/troc_sniffer.h"

namespace cdmp::net {
namespace {
namespace off = game::build_4090;

// Everything below is build 1.0.0.4090 and only used on it. No message sets the
// weather: each client makes its own and only reports it (SyncWeatherStateReq).
// Once a frame the engine (0x42F3270) blends the weathers around the camera
// (0x42EED10) into one result, which the renderer, the effects, the puddles and
// the report read. We are right behind that call: rsi = the weather manager.
constexpr uint32_t kBuild = 0x6B2386B5;
constexpr uintptr_t kAfterBlend = 0x42F32CD;
constexpr uintptr_t kSiteFrom = 0x42F32C5;
constexpr uint8_t kSite[] = {
    0x48, 0x8B, 0xCE, 0xE8, 0x43, 0xBA, 0xFF, 0xFF,  // mov rcx, rsi; call 0x42EED10
    0x48, 0x8B, 0x46, 0x38, 0x48, 0x8D, 0x48, 0x20,  // mov rax, [rsi+38]; lea rcx, [rax+20]
    0x41, 0xBE, 0x48, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0};
// The way the game's own report (0xB50C30) goes to the manager: [[[this]+48]+38].
constexpr uintptr_t kWorldSlot = 0x70AA5B8;

// The result's two blocks: what falls and blows, and the air.
struct Blocks {
    uintptr_t falls = 0, air = 0;
    bool manual = false;  // the game sets this weather by hand and does not blend
    float above = 0;      // the camera over the base of the clouds, m
};
constexpr struct {
    bool air;
    uint32_t at;
} kWhere[kWeatherFields] = {
    {false, 0x170}, {false, 0x16C}, {false, 0x164}, {false, 0x168}, {false, 0x138},  // rain .. wind
    {true, 0xAC},   {true, 0xC8},   {true, 0x9C},   {true, 0xA0},   {true, 0x88},   {true, 0x8C},  // clouds .. haze ratio
};
// Not +0x1AC, the wind of the place, which every reader adds to the wind above:
// the engine writes it anew from its climate map right behind us (0x42F33E9).

constexpr uint16_t kOpSyncWeatherStateReq = 2923;  // 6 f32 (weather_report_agrees)
constexpr uint32_t kTellEveryMs = 60000;

SafetyHookMid g_hook;
std::atomic<int> g_mode{0};
std::atomic<bool> g_broken{false};

std::mutex g_mutex;  // short: the game's frame takes it
WeatherFollow g_follow;
std::array<Weather, 64> g_recent{};  // the last frames: the game's report reaches us a little later
size_t g_frames = 0;
// Sender: the last outside loading screens and cutscenes, and where. Taken
// together: a fast travel must not put the old place's weather at the new one.
std::optional<WeatherEvent> g_ours;
// The game reported the very values we read: only then are they sent or changed.
bool g_proven = false;

// Network thread.
Weather g_sent{};
uint32_t g_last_send = 0, g_seq = 0, g_told_ms = 0;
bool g_waiting_told = false;

uint32_t wall_ms() { return GetTickCount(); }

std::string text(const Weather& w) {
    return std::format("rain {:.2f}, snow {:.2f}, wind {:+.0f} over the place's own, clouds {:.2f}, fog {:.3f}, haze {:.1f}",
                       w[kRain], w[kSnow], w[kWind], w[kClouds], w[kFog], w[kHaze]);
}

template <class T>
T& at(uintptr_t p) {
    return *reinterpret_cast<T*>(p);
}

// Leaves `b` empty when this is not the world's weather, or it has no result yet. False: a fault.
bool find_blocks(uintptr_t manager, Blocks& b) {
    __try {
        const auto world = at<uintptr_t>(off::kImageBase + kWorldSlot);
        const auto scene = world ? at<uintptr_t>(world + 0x48) : 0;
        if (!scene || at<uintptr_t>(scene + 0x38) != manager) return true;
        const auto result = at<uintptr_t>(manager + 0x38), settings = at<uintptr_t>(manager + 0x30);
        if (!result || !settings) return true;
        const auto falls = at<uintptr_t>(result + 0x20), air = at<uintptr_t>(result + 0x28);
        const auto view = at<uintptr_t>(manager + 0xD8);
        if (!falls || !air || !view) return true;
        b = {falls, air, at<uint8_t>(settings + 0x29) != 0, at<float>(view + 0xCC) - at<float>(air + 0xBC)};
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_weather(const Blocks& b, Weather& w) {
    __try {
        for (size_t i = 0; i < kWeatherFields; ++i) w[i] = at<float>((kWhere[i].air ? b.air : b.falls) + kWhere[i].at);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool write_weather(const Blocks& b, const Weather& w) {
    __try {
        for (size_t i = 0; i < kWeatherFields; ++i) at<float>((kWhere[i].air ? b.air : b.falls) + kWhere[i].at) = w[i];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The game's copy of our place in the world.
std::optional<proto::Vec3> our_place() {
    const auto p = game::read<proto::Vec3>(off::kImageBase + off::kStaticPlayerPos);
    if (!p || !std::isfinite(p->x) || !std::isfinite(p->y) || !std::isfinite(p->z)) return std::nullopt;
    if (p->x == 0 && p->y == 0 && p->z == 0) return std::nullopt;
    return p;
}

void give_up() {
    g_broken = true;
    log::error("Weather sync: the weather's memory faulted; off for this session, each keeps their own");
}

// The game's thread, once a frame.
void on_blended(safetyhook::Context& ctx) {
    using Why = WeatherFollow::Why;
    if (g_broken.load(std::memory_order_relaxed)) return;
    Blocks b;
    if (!find_blocks(ctx.rsi, b)) return give_up();
    if (!b.falls) return;
    Weather made;
    if (!read_weather(b, made)) return give_up();
    if (!std::isfinite(b.above) || !std::all_of(made.begin(), made.end(), [](float v) { return std::isfinite(v); })) return;

    const float up = std::clamp(b.above / 50, 0.0f, 1.0f) * 3000;  // the game's formula (fade_from)
    const bool special = b.manual || sniffer_world_loading() || boss_cutscene();
    const bool apply = g_mode.load(std::memory_order_relaxed) == static_cast<int>(TimeSyncMode::Apply);
    std::optional<WeatherEvent> ours;
    if (!apply && !special) {
        if (const auto place = our_place()) {
            ours = WeatherEvent{0, *place, made};
            ours->weather[kCloudFade] = fade_on_ground(made[kCloudFade], up);
        }
    }
    std::optional<Weather> put;
    std::string tell;
    {
        std::lock_guard lock(g_mutex);
        if (apply) {
            const Why before = g_follow.why();
            put = g_follow.step(made, special || !g_proven, up, wall_ms());
            const Why now = g_follow.why();
            if (now != before && now == Why::Show) {
                tell = std::format("the other player's weather comes in over ours (theirs: {}; ours: {}; {:.0f} m apart)",
                                   text(g_follow.theirs()), text(g_follow.own()), g_follow.away_m());
            } else if (now != before && before == Why::Show) {
                tell = now == Why::Silent ? "nothing from the other player for 15 s; our own weather comes back"
                       : now == Why::Same ? "our own weather is like the other player's now; back to it"
                       : now == Why::Far  ? std::format("{:.0f} m apart: each has the weather of their own place; ours comes back",
                                                        g_follow.away_m())
                                          : "a loading screen or a cutscene; our own weather meanwhile";
            }
        }
        g_recent[g_frames++ % g_recent.size()] = put ? *put : made;
        if (ours) g_ours = ours;
    }
    if (put && !write_weather(b, *put)) give_up();
    if (!tell.empty()) log::info("Weather sync: {}", tell);
}

void install() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    uint8_t site[sizeof kSite];
    if (base != off::kImageBase || nt->FileHeader.TimeDateStamp != kBuild ||
        !game::safe_read(base + kSiteFrom, site, sizeof site) || std::memcmp(site, kSite, sizeof site) != 0) {
        log::warn("Weather sync: this game build is not known; each player keeps their own weather");
        return;
    }
    g_hook = safetyhook::create_mid(reinterpret_cast<void*>(base + kAfterBlend), on_blended);
    log::info("Weather sync: hook {}", g_hook ? "installed" : "FAILED to install; each player keeps their own weather");
}

}  // namespace

void weather_sync_set_mode(TimeSyncMode mode) {
    g_mode = static_cast<int>(mode);
    if (mode == TimeSyncMode::Off) return;
    if (!g_hook) install();
    if (g_hook) {
        log::info("Weather sync: {}", mode == TimeSyncMode::Send ? "sending our weather" : "taking the other player's weather");
    }
}

void weather_observe_c2s(const uint8_t* packet, size_t size) {
    uint16_t op;
    if (!g_hook || size < 5) return;
    std::memcpy(&op, packet, 2);
    if (op != kOpSyncWeatherStateReq || size != 5 + 24) return;
    bool agrees = false;
    std::optional<Weather> last;
    {
        std::lock_guard lock(g_mutex);
        if (g_proven) return;
        const size_t n = std::min(g_frames, g_recent.size());
        for (size_t i = 0; i < n && !agrees; ++i) agrees = weather_report_agrees(packet + 5, size - 5, g_recent[i]);
        if (n) last = g_recent[(g_frames - 1) % g_recent.size()];
        g_proven = agrees;
    }
    static int told = 0;
    if (!agrees && ++told > 20) return;
    float r[6];
    std::memcpy(r, packet + 5, sizeof r);
    log::info("Weather sync: the game reports rain {:.2f}, snow {:.2f}, wind {:.0f}, clouds {:.2f}, fog {:.3f}; we read {}: {}", r[0],
              r[1], r[5], r[3], r[4], last ? text(*last) : "nothing",
              agrees ? "our reading is right" : "not the same, nothing is done until they agree");
}

std::optional<proto::GameEvent> weather_sync_tick(uint32_t now_ms) {
    if (g_mode.load() != static_cast<int>(TimeSyncMode::Send) || !g_hook || g_broken.load()) return std::nullopt;
    std::optional<WeatherEvent> ours;
    bool proven;
    {
        std::lock_guard lock(g_mutex);
        ours = g_ours;
        proven = g_proven;
    }
    if (!proven && !g_waiting_told) {
        g_waiting_told = true;
        log::info("Weather sync: ours is not sent yet: the game has to report its own first, to check our reading");
    }
    if (!proven || !ours || !weather_due(ours->weather, g_sent, now_ms - g_last_send)) return std::nullopt;
    ours->seq = ++g_seq;
    g_sent = ours->weather;
    g_last_send = now_ms;
    if (!g_told_ms || now_ms - g_told_ms >= kTellEveryMs) {
        g_told_ms = now_ms;
        log::info("Weather sync: our weather is {} (sent every 5 s and when it changes)", text(ours->weather));
    }
    return proto::GameEvent{proto::EventKind::Weather, ours->encode()};
}

void weather_sync_on_event(const proto::GameEvent& ev) {
    using Why = WeatherFollow::Why;
    if (g_mode.load() != static_cast<int>(TimeSyncMode::Apply) || !g_hook || g_broken.load()) return;
    const auto me = our_place();
    const uint32_t now = wall_ms();
    std::string tell;
    {
        std::lock_guard lock(g_mutex);
        if (!g_follow.take(ev.payload, me, now)) return;
        const Why why = g_follow.why();
        if ((why == Why::Far || why == Why::Held || !g_proven) && now - g_told_ms >= kTellEveryMs &&
            weather_differs(g_follow.own(), g_follow.theirs())) {
            tell = std::format("ours is {}; theirs is {}; not followed: {}", text(g_follow.own()), text(g_follow.theirs()),
                               !g_proven         ? "the game has to report its own first, to check our reading"
                               : why == Why::Far ? std::format("{:.0f} m apart, each has the weather of their own place",
                                                               g_follow.away_m())
                                                 : "a loading screen or a cutscene");
        }
    }
    if (tell.empty()) return;
    g_told_ms = now;
    log::info("Weather sync: {}", tell);
}

}  // namespace cdmp::net
