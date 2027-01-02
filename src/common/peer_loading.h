#pragma once
// The other player's loading screens (RelKind::Loading). While their game
// loads, the link can go quiet for longer than the normal session timeout;
// the receiver raises its timeout to 60 s from "loading started" and puts it
// back once "loading ended" came AND their traffic flows again (a datagram
// within the last second, at least 1 s after the end), or 10 s after the end
// at most. A start without an end keeps it raised for kMaxLoadingMs at most.
//
// The base timeout is the session's normal one (5 s, or 1 h with [net]
// debug_no_timeout=1). Pure logic, unit-tested.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

namespace cdmp {

class PeerLoadWatch {
public:
    static constexpr uint32_t kLoadingTimeoutMs = 60000;
    static constexpr uint32_t kQuietMs = 1000;
    static constexpr uint32_t kGraceMs = 10000;
    static constexpr uint32_t kMaxLoadingMs = 300000;

    enum class State { Idle, Loading, Restoring };

    explicit PeerLoadWatch(uint32_t base_timeout_ms = 5000) : base_(base_timeout_ms) {}
    void set_base_timeout(uint32_t ms) { base_ = ms; }

    // The other player's notice. Returns true when it changes what we show.
    bool on_notice(bool loading, uint32_t now_ms) {
        if (loading) {
            const bool was = state_ == State::Loading;
            state_ = State::Loading;
            since_ms_ = now_ms;
            return !was;
        }
        if (state_ != State::Loading) return false;  // an end without a start
        state_ = State::Restoring;
        since_ms_ = now_ms;
        return true;
    }

    // Any datagram from the other player.
    void on_traffic(uint32_t now_ms) {
        last_traffic_ms_ = now_ms;
        has_traffic_ = true;
    }

    // The session timeout to use now (call every loop).
    uint32_t timeout_ms(uint32_t now_ms) {
        const uint32_t raised = std::max(base_, kLoadingTimeoutMs);
        if (state_ == State::Loading) {
            if (now_ms - since_ms_ < kMaxLoadingMs) return raised;
            state_ = State::Idle;  // never said it ended: give up waiting
            ++expired_;
            return base_;
        }
        if (state_ == State::Restoring) {
            const uint32_t after_end = now_ms - since_ms_;
            // Traffic later than the end notice, still coming, for a second at least.
            const bool flowing = has_traffic_ && static_cast<int32_t>(last_traffic_ms_ - since_ms_) > 0 &&
                                 now_ms - last_traffic_ms_ <= kQuietMs && after_end >= kQuietMs;
            if (!flowing && after_end < kGraceMs) return raised;
            state_ = State::Idle;
        }
        return base_;
    }

    State state() const { return state_; }
    // For the overlay: from "started" until "ended" (not during the restore).
    bool peer_loading() const { return state_ == State::Loading; }
    uint64_t expired() const { return expired_; }

    // Link lost or a new partner: nothing they said applies any more.
    void reset() {
        state_ = State::Idle;
        has_traffic_ = false;
    }

    // Wire format of the notice: one byte, 1 = started, 0 = ended.
    static std::vector<uint8_t> encode(bool loading) { return {static_cast<uint8_t>(loading ? 1 : 0)}; }
    static std::optional<bool> decode(std::span<const uint8_t> b) {
        if (b.size() != 1 || b[0] > 1) return std::nullopt;
        return b[0] == 1;
    }

private:
    uint32_t base_;
    State state_ = State::Idle;
    uint32_t since_ms_ = 0;
    uint32_t last_traffic_ms_ = 0;
    bool has_traffic_ = false;
    uint64_t expired_ = 0;
};

// Where the other player is, for what the two worlds cannot share: a scene, or another area (boss
// rematch, story level, dream). The same RelKind as the notice above with more bytes, which
// PeerLoadWatch::decode refuses: older builds ignore it.
struct PlayerPlace {
    static constexpr uint32_t kOnTheWay = 0xFFFFFFFF;  // left one area, not yet in the next
    static constexpr uint32_t kMaxArea = 0xFFFFFF;

    // The game's FieldInfo key: static data, the same on both PCs (100 = the open world). 0 = not known.
    uint32_t area = 0;
    bool scene = false;

    bool operator==(const PlayerPlace&) const = default;

    // What the game called our area. A hash, a float or an address there would mean that we read the
    // wrong bytes: not known.
    static constexpr uint32_t known(uint32_t key) { return key <= kMaxArea ? key : 0; }

    // The area to tell, after `told`. `arrived`: we stand in the one named `now`; before that our position
    // is still the old one or none, and their game must not put our figure there.
    static constexpr uint32_t next(uint32_t told, uint32_t now, bool arrived) {
        return told && now && now != told && !arrived ? kOnTheWay : now;
    }

    // Positions of one mean nothing to the other. Never because of an area we do not know.
    static constexpr bool apart(uint32_t ours, uint32_t theirs) {
        return ours && theirs && (ours != theirs || ours == kOnTheWay);
    }

    // Wire: u8 2 | u8 1 = in a scene | u32 area.
    static std::vector<uint8_t> encode(const PlayerPlace& p) {
        std::vector<uint8_t> b(6);
        b[0] = 2;
        b[1] = p.scene ? 1 : 0;
        std::memcpy(b.data() + 2, &p.area, 4);
        return b;
    }
    static std::optional<PlayerPlace> decode(std::span<const uint8_t> b) {
        if (b.size() != 6 || b[0] != 2 || b[1] > 1) return std::nullopt;
        uint32_t area = 0;
        std::memcpy(&area, b.data() + 2, 4);
        return PlayerPlace{area == kOnTheWay ? area : known(area), b[1] == 1};
    }
};

}  // namespace cdmp
