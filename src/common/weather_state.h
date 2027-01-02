#pragma once
// Weather sync: wire format and rules (weather_sync.h uses it).
// Pure logic, unit-tested.
//
// Every game makes its own weather. What it shows is one block of values that
// the engine blends together, every frame, from all the weathers around the
// camera. The host sends the ones that make up the weather; the guest lays
// them over its own with a growing weight, as the engine does with two of its
// own.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <vector>

#include "common/protocol.h"

namespace cdmp {

// In wire order. The game derives some from others (droplets from the rain,
// the fade range from the clouds, the fog's base from the fog, the ratio from
// the haze). They travel too: a mix of the two games' values is a weather the
// game never makes, like rain out of a clear sky.
enum WeatherField : size_t {
    kRain, kSnow, kDroplets, kDropletRate, kWind, kClouds, kCloudFade, kFog, kFogBase, kHaze, kHazeRatio,
    kWeatherFields
};
using Weather = std::array<float, kWeatherFields>;

struct WeatherRange {
    float min, max;  // what the game's own simulation can make (build 4090)
    float visible;   // a difference one notices
};
inline constexpr float kDerived = std::numeric_limits<float>::infinity();  // never decides: it follows from the others
inline constexpr std::array<WeatherRange, kWeatherFields> kWeatherRange{{
    {0, 1, 0.05f},        // rain
    {0, 1, 0.05f},        // snow
    {0, 1, kDerived},     // rain droplets
    {0, 1, kDerived},     // and their rate
    {-60, 60, 2},         // wind on top of the place's own (each game adds that by itself)
    {0, 1, 0.05f},        // clouds: 0.25 clear, 0.75 overcast
    {0, 5000, kDerived},  // cloud fade range as seen from the ground, m
    {0, 1, 0.02f},        // fog: 0.007 none
    {0, 2000, kDerived},  // fog base, m
    {0, 100, 3},          // haze: 0.25 none, 30 thick
    {0, 1, kDerived},     // haze ratio
}};

inline bool weather_differs(const Weather& a, const Weather& b, float times = 1.0f) {
    for (size_t i = 0; i < kWeatherFields; ++i) {
        if (std::fabs(a[i] - b[i]) > kWeatherRange[i].visible * times) return true;
    }
    return false;
}

// Clouds near the camera fade away, and up to 3000 m further (`up`) while the
// camera is above them. That part is the viewer's own and does not travel.
// The game's formula (0xF20300): up + part * (5000 - up), the part from the clouds.
inline float fade_on_ground(float fade, float up) { return (fade - up) / (5000 - up) * 5000; }
inline float fade_from(float on_ground, float up) { return up + on_ground / 5000 * (5000 - up); }

// EventKind::Weather: u32 seq | f32 x, y, z of the sender | the values. The
// whole state every time, so a lost event does not matter.
struct WeatherEvent {
    static constexpr size_t kSize = 4 + 12 + 4 * kWeatherFields;
    uint32_t seq = 0;
    proto::Vec3 at;
    Weather weather{};

    std::vector<uint8_t> encode() const {
        const float pos[3] = {at.x, at.y, at.z};
        Weather w = weather;  // a special weather may go past what the other side accepts
        for (size_t i = 0; i < kWeatherFields; ++i) w[i] = std::clamp(w[i], kWeatherRange[i].min, kWeatherRange[i].max);
        std::vector<uint8_t> b(kSize);
        std::memcpy(b.data(), &seq, 4);
        std::memcpy(b.data() + 4, pos, 12);
        std::memcpy(b.data() + 16, w.data(), 4 * kWeatherFields);
        return b;
    }
    static std::optional<WeatherEvent> decode(const std::vector<uint8_t>& b) {
        if (b.size() != kSize) return std::nullopt;
        WeatherEvent e;
        float pos[3];
        std::memcpy(&e.seq, b.data(), 4);
        std::memcpy(pos, b.data() + 4, 12);
        std::memcpy(e.weather.data(), b.data() + 16, 4 * kWeatherFields);
        for (float v : pos) {
            if (!std::isfinite(v)) return std::nullopt;
        }
        e.at = {pos[0], pos[1], pos[2]};
        for (size_t i = 0; i < kWeatherFields; ++i) {
            // Written so that NaN fails too.
            if (!(e.weather[i] >= kWeatherRange[i].min && e.weather[i] <= kWeatherRange[i].max)) return std::nullopt;
        }
        return e;
    }
};

// Host: a change goes out at most once a second, and everything every 5 s.
inline bool weather_due(const Weather& now, const Weather& sent, uint32_t since_ms) {
    return since_ms >= 5000 || (since_ms >= 1000 && weather_differs(now, sent, 0.2f));
}

// SyncWeatherStateReq (24 B): f32 rain | snow | temperature | clouds | fog |
// wind, what the client tells its server that it shows. True if clouds and fog
// say what we read: the proof that we read, and change, the right values. (Its
// rain is less than ours when the camera is above the clouds.)
inline bool weather_report_agrees(const uint8_t* payload, size_t size, const Weather& shown) {
    if (size != 24) return false;
    float clouds, fog;
    std::memcpy(&clouds, payload + 12, 4);
    std::memcpy(&fog, payload + 16, 4);
    const float our_fog = std::max(shown[kFog], std::min(shown[kHaze], 100.0f) * 0.01f);  // the game's formula
    // It reaches us a moment later, and weather moves by 0.03 a second.
    return std::fabs(clouds - shown[kClouds]) <= 0.1f && std::fabs(fog - our_fog) <= 0.1f;
}

// The guest's side: whether the host's weather is shown, and how much of it.
// take() comes from the network thread and step() from the game's: the caller
// locks.
class WeatherFollow {
public:
    static constexpr int32_t kSilenceMs = 15000;  // three events lost in a row
    static constexpr int32_t kMinGapMs = 500;     // the host sends one a second at most
    // Weather belongs to a place: far apart, the snow of the host's mountains
    // would fall on the guest's desert. Close, both stand under the same sky.
    // A horse takes about as long for 500 m as the change does.
    static constexpr float kNearM = 500.0f, kFarM = 700.0f;
    static constexpr float kPerSecond = 0.03f;  // the pace of the game's own rain: 33 s from none to full

    enum class Why { Silent, Held, Far, Same, Show };

    // An event; `me` = where we stand. False: garbage, out of order, repeated or too soon.
    bool take(const std::vector<uint8_t>& payload, const std::optional<proto::Vec3>& me, uint32_t now_ms) {
        const auto ev = WeatherEvent::decode(payload);
        if (!ev) return false;
        // After a silence any number will do: the host may have restarted its game.
        if (heard(now_ms) && (static_cast<int32_t>(ev->seq - seq_) <= 0 || since(now_ms, at_ms_) < kMinGapMs)) {
            return false;
        }
        heard_ = true;
        seq_ = ev->seq;
        at_ms_ = now_ms;
        theirs_ = ev->weather;
        if (me) {  // cannot be read for a moment now and then: then the last answer stands
            away_m_ = std::hypot(ev->at.x - me->x, ev->at.y - me->y, ev->at.z - me->z);
            near_ = away_m_ < (near_ ? kFarM : kNearM);
        }
        return true;
    }

    // One frame: `made` is what the engine just blended, `hold` keeps our own
    // weather at once (behind a loading screen nobody sees the change, and a
    // cutscene has weather of its own), `up` is for fade_from. Returns what to
    // show instead, if anything.
    std::optional<Weather> step(const Weather& made, bool hold, float up, uint32_t now_ms) {
        const float dt = std::clamp(since(now_ms, stepped_ms_), 0, 100) / 1000.0f;
        stepped_ms_ = now_ms;
        for (size_t i = 0; i < kWeatherFields; ++i) {
            // Exactly what we wrote last time: the engine left it alone, and our own is what it was.
            // One by one: when the game sets its weather by hand it writes only the rain and snow anew.
            if (weight_ == 0 || made[i] != shown_[i]) own_[i] = made[i];
        }
        if (hold) {
            weight_ = 0;
            heard_ = false;  // where we both stand may have changed: wait for a new event
        }
        why_ = hold ? Why::Held : decide(now_ms);
        if (why_ == Why::Show) {
            if (weight_ == 0) aim_ = theirs_;
            weight_ = std::min(1.0f, weight_ + kPerSecond * dt);
        } else {
            weight_ = std::max(0.0f, weight_ - kPerSecond * dt);
        }
        if (weight_ == 0) {  // what we wrote last goes too, if the engine does not write over it
            return made == own_ ? std::nullopt : std::optional(own_);
        }
        for (size_t i = 0; i < kWeatherFields; ++i) {
            if (why_ == Why::Show) {  // theirs comes in steps
                const float most = (kWeatherRange[i].max - kWeatherRange[i].min) * kPerSecond * dt;
                aim_[i] += std::clamp(theirs_[i] - aim_[i], -most, most);
            }
            const float aim = i == kCloudFade ? fade_from(aim_[i], up) : aim_[i];
            shown_[i] = own_[i] + (aim - own_[i]) * weight_;
        }
        return shown_;
    }

    Why why() const { return why_; }
    const Weather& own() const { return own_; }
    const Weather& theirs() const { return theirs_; }
    float away_m() const { return away_m_; }

private:
    static int32_t since(uint32_t now_ms, uint32_t then_ms) { return static_cast<int32_t>(now_ms - then_ms); }
    bool heard(uint32_t now_ms) const { return heard_ && since(now_ms, at_ms_) <= kSilenceMs; }
    Why decide(uint32_t now_ms) const {
        if (!heard(now_ms)) return Why::Silent;
        if (!near_) return Why::Far;
        return weather_differs(own_, theirs_, why_ == Why::Show ? 0.5f : 1.0f) ? Why::Show : Why::Same;
    }

    bool heard_ = false, near_ = false;
    uint32_t seq_ = 0, at_ms_ = 0, stepped_ms_ = 0;
    float away_m_ = 0, weight_ = 0;
    Why why_ = Why::Silent;
    Weather own_{}, theirs_{}, aim_{}, shown_{};
};

}  // namespace cdmp
