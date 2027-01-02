#pragma once
// Revive your partner (0.5.70, [coop] partner_revive, on by default since 0.5.71):
// stand by the other player while they are down and hold the revive button
// (E, A, cross) for 3 s. Their own game then sends its server the game's own
// ReviveReq{player, 0, 1, 0, 1}: type 0 where they fell, 30 % health, and the
// last 1 = free (without it the server takes a revival item from them, or
// refuses when they have none). That 1 is read from the exe; the evening of
// 12-31 proved the 0, so the tries of one death take turns: free, item, free...
// Never while their own checkpoint revive runs (two revives at once left a
// player with no HUD) or while loading.
//
// That request alone does not end the game's own death scene, which then
// hides HUD and menu for good and lets the next death open no screen at all
// (first evening, 12-31). Rescue below cleans up after every way of getting
// up, and gets up a player whose game offers no way to.
//
// Wire (RelKind::Revive, reliable): u8 type | u32 death number.
//   Down   (dead side -> other): "I died", with my death number
//   Revive (reviver -> dead side): "get up", for that death number
//   Up     (dead side -> other): "I'm up" (any way)
// Older builds acknowledge and drop the kind.

#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace cdmp::revive {

enum class Type : uint8_t { Down = 0, Revive = 1, Up = 2 };
struct Msg {
    Type type = Type::Down;
    uint32_t seq = 0;
};
inline constexpr size_t kSize = 5;

inline std::vector<uint8_t> encode(const Msg& m) {
    std::vector<uint8_t> b(kSize);
    b[0] = static_cast<uint8_t>(m.type);
    std::memcpy(b.data() + 1, &m.seq, 4);
    return b;
}
inline std::optional<Msg> decode(const std::vector<uint8_t>& b) {
    if (b.size() != kSize || b[0] > static_cast<uint8_t>(Type::Up)) return std::nullopt;
    Msg m;
    m.type = static_cast<Type>(b[0]);
    std::memcpy(&m.seq, b.data() + 1, 4);
    if (m.seq == 0) return std::nullopt;
    return m;
}

inline constexpr uint32_t kHoldMs = 3000;      // hold the revive button this long
inline constexpr float kRangeM = 3.5f;         // from their copy
inline constexpr uint32_t kSettleMs = 1500;    // let the death screen open first
inline constexpr uint32_t kResendMs = 5000;    // a reviver may try again after this
inline constexpr uint32_t kAnswerMs = 4000;    // our ReviveReq was answered by now, or dropped unsent (3 s)
inline constexpr uint32_t kOwnReviveMs = 60000;  // a respawn with its loading screen is over by now; 13 s seen

// The side that died.
struct DeadSide {
    bool dead = false;
    uint32_t seq = 0;          // our deaths this session
    uint32_t dead_ms = 0;
    bool self_reviving = false;  // we started our own checkpoint revive
    uint32_t self_ms = 0;        // and when
    bool loading_seen = false;   // the loading screen of that revive, or of a save, came
    bool revive_sent = false;    // we sent the ReviveReq for this death
    bool by_friend = false;      // and the other player asked for it
    uint32_t sent_ms = 0;

    uint32_t on_dead(uint32_t now_ms) {
        dead = true;
        ++seq;
        dead_ms = now_ms;
        self_reviving = loading_seen = revive_sent = by_friend = false;
        return seq;
    }
    void on_up() { dead = false; }
    void on_self_revive(uint32_t now_ms) {
        if (dead) self_reviving = true, self_ms = now_ms;
    }
    // It still runs. One the server refused, or that never came, does not keep them down for good.
    bool self_runs(uint32_t now_ms) const { return dead && self_reviving && now_ms - self_ms < kOwnReviveMs; }
    // A save loaded from the death screen brings no ReviveAck: once in the world again we are up.
    bool loaded(bool loading, bool in_world) {
        if (!dead || !self_reviving) return false;
        loading_seen |= loading;
        return loading_seen && !loading && in_world;
    }
    // A Revive from the other player: true = send the ReviveReq now (never two at once).
    bool accept(uint32_t for_seq, uint32_t now_ms, bool loading) {
        if (!dead || self_runs(now_ms) || loading || for_seq != seq) return false;
        if (now_ms - dead_ms < kSettleMs || waiting(now_ms)) return false;
        sent(now_ms);
        return by_friend = true;
    }
    bool waiting(uint32_t now_ms) const { return dead && revive_sent && now_ms - sent_ms < kAnswerMs; }
    void sent(uint32_t now_ms) {
        revive_sent = true;
        self_reviving = false;  // given up
        sent_ms = now_ms;
    }
};

// The side that revives: hold progress while in range with the key down.
struct Reviver {
    bool partner_down = false;
    uint32_t partner_seq = 0;
    uint32_t held_ms = 0;
    uint32_t last_ms = 0;
    uint32_t sent_ms = 0;
    bool sent = false;

    void on_down(uint32_t seq) {
        partner_down = true;
        partner_seq = seq;
        held_ms = 0;
        sent = false;
    }
    void on_up() {
        partner_down = false;
        held_ms = 0;
    }
    enum class Step { None, OutOfRange, Prompt, Holding, Send };
    Step step(float distance_m, bool key_down, uint32_t now_ms) {
        const uint32_t dt = last_ms ? now_ms - last_ms : 0;
        last_ms = now_ms;
        if (!partner_down) return Step::None;
        if (sent && now_ms - sent_ms < kResendMs) return Step::None;
        if (!(distance_m >= 0.0f) || distance_m > kRangeM) {
            held_ms = 0;
            return Step::OutOfRange;
        }
        if (!key_down) {
            held_ms = 0;
            return Step::Prompt;
        }
        held_ms += dt > 200 ? 200 : dt;  // a hitch does not count as holding
        if (held_ms < kHoldMs) return Step::Holding;
        held_ms = 0;
        sent = true;
        sent_ms = now_ms;
        return Step::Send;
    }
    float progress() const { return held_ms >= kHoldMs ? 1.0f : static_cast<float>(held_ms) / kHoldMs; }
};

// What the game shows a dead player (net/menu_pause.h reads it).
enum class Screen : uint8_t {
    Unknown,  // the death scene is on, but the screen itself was never found: we cannot tell
    None,     // nothing to press
    Opening,  // the screen is there, its choices are not
    Offered,  // it waits for the player's choice
    Pressed,  // a choice was made
};
inline constexpr uint8_t kNoType = 0x10;       // the game's own "no revive chosen"
struct Scene {
    bool valid = false;   // our character could be read just now
    bool dead = false;
    bool over = false;    // the death scene is on: no HUD, no menu
    Screen screen = Screen::Unknown;
    uint8_t pending = kNoType;  // the revive the game asked its server for and has not finished
};

// Nobody stays stuck. Dead: when the game offers no way up for a while, its own respawn is asked for (Respawn,
// what the button "revive point" does), and if that does not come either, they get up where they lie (GetUp, the
// request a friend's revive makes; twice, in its two forms). No more than that a death, never while the game's own screen waits for a choice or a
// loading runs; a player who presses and holds the button is believed over what we read (one still held from before
// the death, over the friend who lay there, asks for nothing). Alive again: whatever is left of the
// death scene is ended (EndScene: nothing happens if the game did that itself), and if HUD and menu are still
// hidden, its UI phase is switched off (CloseScreen).
struct Rescue {
    enum class Act { None, EndScene, CloseScreen, Respawn, GetUp };
    static constexpr uint32_t kNoScreenMs = 10000;   // the game opens it about 1 s after the death
    static constexpr uint32_t kNoWayUpMs = 5000;
    static constexpr uint32_t kOpeningMs = 30000;    // its choices come after 15 s at the latest
    static constexpr uint32_t kPressedMs = 6000;     // a choice fades out and is sent within 2 s
    static constexpr uint32_t kHereMs = 10000;       // the server answered in 30 ms
    static constexpr uint32_t kLoadingMs = kOwnReviveMs;
    static constexpr uint32_t kAskAfterMs = 3000;    // a hold counts from this long after the death
    static constexpr uint32_t kAskOfferedMs = 6000;  // and takes this long while the game's screen seems to work
    static constexpr uint32_t kAskGapMs = 5000;      // between two that were asked for
    static constexpr uint32_t kUpMs = 500;           // up by our request: the game leaves the scene on
    static constexpr uint32_t kOwnUpMs = 4000;       // up by the game's own way: it ends the scene itself
    static constexpr uint32_t kUpPendingMs = 8000;   // or this long while the game still says it revives
    static constexpr uint32_t kSureMs = 1000;
    static constexpr uint32_t kCloseGapMs = 1000;
    static constexpr int kCloseTries = 4;            // EndScene twice, then CloseScreen

    bool dead = false;
    uint32_t dead_ms = 0, bad_ms = 0, held_ms = 0, last_ms = 0, act_ms = 0, up_ms = 0;
    int bad = -1;      // what kept them down at the last step
    int acts = 0;      // this death
    bool scene = false;  // the death scene of one of our deaths may still be on
    int closes = 0;
    int asked = 0;       // our own ReviveReqs for this death (the caller counts them)
    bool let_go = false;  // the button was up once since the death

    // `s` with dead set when either the game's memory or its messages say so; `busy` = a loading runs or a revive
    // was sent just now; `held` = the revive button is down.
    Act step(const Scene& s, bool busy, bool held, uint32_t now_ms) {
        const uint32_t dt = last_ms ? now_ms - last_ms : 0;
        last_ms = now_ms;
        if (s.dead != dead) {
            dead = s.dead;
            (dead ? dead_ms : up_ms) = now_ms;
            bad = -1, acts = 0, closes = 0, held_ms = 0;
            scene |= dead;
            if (dead) asked = 0, let_go = false;
        }
        let_go |= !held;
        if (busy) {
            bad = -1, held_ms = 0, up_ms = now_ms;
            return Act::None;
        }
        return dead ? step_dead(s, held && let_go, dt, now_ms) : step_up(s, now_ms);
    }
    // The game has shown us alive for a moment now, outside of a loading.
    bool surely_up(uint32_t now_ms) const { return !dead && now_ms - up_ms >= kSureMs; }
    // Nothing the game shows lets them get up, as far as we can tell: time to tell them about the button.
    bool no_way_up(const Scene& s, uint32_t now_ms) const {
        return dead && now_ms - dead_ms >= kNoWayUpMs && s.pending == kNoType &&
               (s.screen == Screen::None || s.screen == Screen::Unknown);
    }

private:
    Act step_dead(const Scene& s, bool held, uint32_t dt, uint32_t now_ms) {
        const bool asked_game = s.pending != kNoType;
        const int now_bad = asked_game ? 100 + s.pending : static_cast<int>(s.screen);
        if (now_bad != bad) bad = now_bad, bad_ms = now_ms;
        const uint32_t lasts = now_ms - bad_ms;

        held_ms = held && now_ms - dead_ms >= kAskAfterMs ? held_ms + (dt > 200 ? 200 : dt) : 0;
        const bool answers = asked_game && lasts < (s.pending ? kLoadingMs : kHereMs);
        if (held_ms >= (s.screen == Screen::Offered ? kAskOfferedMs : kHoldMs) && !answers &&
            (!acts || now_ms - act_ms >= kAskGapMs)) {
            return act(s, now_ms);
        }
        uint32_t patience = 0;  // 0 = for ever
        if (asked_game) patience = s.pending ? kLoadingMs : kHereMs;
        else if (s.screen == Screen::None || (s.screen == Screen::Unknown && acts)) patience = kNoScreenMs;
        else if (s.screen == Screen::Opening) patience = kOpeningMs;
        else if (s.screen == Screen::Pressed) patience = kPressedMs;
        if (!patience || lasts < patience || acts >= 3 || (acts && now_ms - act_ms < kNoScreenMs)) return Act::None;
        return act(s, now_ms);
    }
    Act act(const Scene& s, uint32_t now_ms) {
        held_ms = 0;
        act_ms = now_ms;
        // The game takes no second request while one is open, and none from us while we cannot read it.
        const bool can_ask = s.valid && s.pending == kNoType && !acts;
        acts = can_ask ? 1 : acts < 2 ? 2 : 3;
        return can_ask ? Act::Respawn : Act::GetUp;
    }
    Act step_up(const Scene& s, uint32_t now_ms) {
        const uint32_t wait = s.pending != kNoType ? kUpPendingMs : asked ? kUpMs : kOwnUpMs;
        if (!scene || now_ms - up_ms < wait) return Act::None;
        // Ending a stage can start one that waited behind it, so look a moment longer.
        if (closes && !s.over && now_ms - act_ms >= 2 * kCloseGapMs) scene = false;
        if (!scene || closes >= kCloseTries || (closes && (!s.over || now_ms - act_ms < kCloseGapMs))) return Act::None;
        act_ms = now_ms;
        return closes++ < 2 ? Act::EndScene : Act::CloseScreen;
    }
};

}  // namespace cdmp::revive
