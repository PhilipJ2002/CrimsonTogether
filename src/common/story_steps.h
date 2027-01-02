#pragma once
// Shared quests ([coop] share_story): wire format and rules (story_share.h uses it).
//
// The game runs a quest as "stages": charts of states, each with events (switches) and branches (the ways
// on). The client asks its own server for both, and the server says yes or no. So:
//   Stages  our own game's active stages and the state each is in, from its own messages;
//   Host    the steps our real client asked for, once our own server went along with them. Those of the
//           stages still running, or over for some minutes only, go out again every while: the guest may only now
//           share (its game or the link was gone), or have loaded a save;
//   Guest   the host's steps, in order, each asked of our own server once our stage is in the very state
//           theirs was in, and our own client had as long there as theirs to go on by itself. Until then it waits;
//           not for ever, once the host is done with a quest we are not on. What our own game did first is not asked
//           for, nor what the host was done with before we came to it: in doubt the guest does it alone.
// The guest's server still checks a step against its own world, and refuses what does not hold there.
// A stage that a boss leads is left out: each game plays its own (boss_share.h).
//
// Wire (RelKind::Story, reliable, host -> guest):
//   u32 run | u32 seq | u8 kind | u32 stage key | u32 stage name hash | u32 state | u32 number | u8 stage over | u32 try
//   Branch adds: u8 | u8 (the request's last two bytes) | u8 the client ended it | u32 ms it took | u32 ms in the state
// The number a game gives a running stage (u64) is only its own: it never goes out.
// Pure logic, unit-tested. Layouts of the game's messages: 1.0.0.4090.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <vector>

namespace cdmp::story {

// ---- the game's own messages about stages (payload, without the packet header)

enum class What : uint8_t {
    Start,      // PrepareSequencerAck
    AskEvent,   // UpdateStageChartEventReq
    Event,      // UpdateStageChartEventAck (a refusal has no answer)
    AskBranch,  // StageBranchStateReq
    AskEnd,     // StageBranchStateDelayEndReq: a branch that waits for the client goes on
    Taken,      // StageOnBranchEventAck: the branch was accepted; the stage has not moved yet
    Moved,      // StageBranchStateAck: the stage is in a new state
    Refused,    // StageBranchStateNak
    NoWait,     // StageBranchStateFailAck: the answer to an AskEnd where nothing waited, and to nothing else
    Failed,     // SequencerStageFailAck: that branch was a failure (the player died, left the area...)
    Ended,      // DeleteSequencerAck
};

struct Msg {
    What what = What::Start;
    uint64_t id = 0;                 // the running stage's number in this game
    uint32_t key = 0, name = 0;      // Start: its key in the game's stage table and the hash of its name
    uint32_t state = 0, number = 0;  // index of the state; of the event or branch in it
    uint8_t a = 0, b = 0;            // events: on; AskBranch: its last two bytes; Ended: the reason (0 = done)
};

inline std::optional<Msg> read(What what, std::span<const uint8_t> p) {
    const auto u32 = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, p.data() + at, 4);
        return v;
    };
    const auto u64 = [&](size_t at) { return u32(at) | uint64_t{u32(at + 4)} << 32; };
    const size_t n = p.size();
    // Messages with a list say first whether they are whole (4) or a part of one (1, 2, 3).
    const auto fits = [&](size_t head, size_t entry) { return n >= head && (n - head) % entry == 0 && p[0] == 4; };
    Msg m{.what = what};
    switch (what) {
        case What::Start:  // u8 4 | ... | u64 id at 9 | ... | u32 name at 0x1B | u32 key at 0x1F | ...
            if (n < 0x5C || p[0] != 4) return std::nullopt;
            m.id = u64(9), m.name = u32(0x1B), m.key = u32(0x1F);
            break;
        case What::AskEvent:  // u64 id | u32 state | u32 event | u8 on
            if (n != 17) return std::nullopt;
            m.id = u64(0), m.state = u32(8), m.number = u32(12), m.a = p[16];
            break;
        case What::Event:  // u8 4 | u32 player | u64 id | u32 state | u32 event | u8 on | n x 8 B
            if (!fits(22, 8)) return std::nullopt;
            m.id = u64(5), m.state = u32(13), m.number = u32(17), m.a = p[21];
            break;
        case What::AskBranch:  // u64 id | u32 branch | u8 | u8
            if (n != 14) return std::nullopt;
            m.id = u64(0), m.number = u32(8), m.a = p[12], m.b = p[13];
            break;
        case What::AskEnd:  // u64 id
            if (n != 8) return std::nullopt;
            m.id = u64(0);
            break;
        case What::Taken:  // u8 4 | u32 player | u64 id | u32 branch | u8 | n x 11 B
            if (!fits(18, 11)) return std::nullopt;
            m.id = u64(5), m.number = u32(13);
            break;
        case What::Moved:  // u8 4 | u32 player | u64 id | u32 new state | u32 branch (-1: the server's own) | n x 8 B
            if (!fits(21, 8)) return std::nullopt;
            m.id = u64(5), m.state = u32(13), m.number = u32(17);
            break;
        case What::Refused:  // u32 player | u64 id
        case What::NoWait:   // the same | u32 -1
            if (n != (what == What::Refused ? 12 : 16)) return std::nullopt;
            m.id = u64(4);
            break;
        case What::Failed:  // u8 4 | u32 player | u64 id | u32 branch | n x u32
            if (!fits(17, 4)) return std::nullopt;
            m.id = u64(5), m.number = u32(13);
            break;
        case What::Ended:  // u32 player | u64 id | u32 | u8 reason
            if (n != 17) return std::nullopt;
            m.id = u64(4), m.a = p[16];
            break;
    }
    if (!(m.id & 0x1FFFFFFF)) return std::nullopt;  // the game's own test of a stage number
    return m;
}

// Payload of one of the three requests.
inline std::vector<uint8_t> payload_of(const Msg& m) {
    std::vector<uint8_t> b;
    const auto put = [&b](const auto& v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        b.insert(b.end(), p, p + sizeof v);
    };
    put(m.id);
    if (m.what == What::AskEvent) put(m.state), put(m.number), put(m.a);
    if (m.what == What::AskBranch) put(m.number), put(m.a), put(m.b);
    return b;
}

// ---- the wire

inline constexpr uint32_t kUnknown = 0xFFFFFFFF;
inline constexpr uint32_t kMaxNumber = 4096;     // of a state, an event or a branch
inline constexpr uint32_t kMaxTookMs = 300000;
inline constexpr uint32_t kMaxStayedMs = 3600000;

enum class Kind : uint8_t { Event = 1, Branch = 2 };

struct Step {
    uint32_t run = 0, seq = 0;       // one run of the host's game, and 1, 2, 3... in it
    Kind kind = Kind::Event;
    uint32_t key = 0, name = 0;      // the stage: the same on both PCs
    uint32_t state = 0, number = 0;  // the state it was in; the event switched on, or the branch taken
    bool over = false;               // that stage has come to its end in the host's game
    uint32_t attempt = 0;            // another number: it began again there, or failed and went back
    bool a = false, b = false;       // the branch request's last two bytes: set, the server waits for the client
    bool ended = false;              // the host's client ended that wait (What::AskEnd)
    uint32_t took_ms = 0;            // from accepted to moved, in the host's game
    uint32_t stayed_ms = 0;          // for how long the host's stage was in that state before
};
inline constexpr size_t kEventSize = 30, kBranchSize = 41;

inline std::vector<uint8_t> encode(const Step& s) {
    std::vector<uint8_t> b;
    const auto put = [&b](const auto& v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        b.insert(b.end(), p, p + sizeof v);
    };
    put(s.run), put(s.seq), put(s.kind), put(s.key), put(s.name), put(s.state), put(s.number), put(s.over);
    put(s.attempt);
    if (s.kind == Kind::Branch) put(s.a), put(s.b), put(s.ended), put(s.took_ms), put(s.stayed_ms);
    return b;
}
inline std::optional<Step> decode(std::span<const uint8_t> b) {
    if (b.size() != kEventSize && b.size() != kBranchSize) return std::nullopt;
    const auto u32 = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, b.data() + at, 4);
        return v;
    };
    const bool branch = b.size() == kBranchSize;
    if (b[8] != static_cast<uint8_t>(branch ? Kind::Branch : Kind::Event)) return std::nullopt;
    Step s{u32(0), u32(4), branch ? Kind::Branch : Kind::Event, u32(9), u32(13), u32(17), u32(21)};
    if (b[25] > 1) return std::nullopt;
    s.over = b[25], s.attempt = u32(26);
    if (branch) {
        if (b[30] > 1 || b[31] > 1 || b[32] > 1) return std::nullopt;
        s.a = b[30], s.b = b[31], s.ended = b[32], s.took_ms = u32(33), s.stayed_ms = u32(37);
    }
    if (!s.run || !s.seq || !s.key || !s.name || s.state >= kMaxNumber || s.number >= kMaxNumber ||
        s.took_ms > kMaxTookMs || s.stayed_ms > kMaxStayedMs) {
        return std::nullopt;
    }
    return s;
}

// The same request of the same stage: one that goes round in one state asks it again every lap.
inline bool same_request(const Step& a, const Step& b) {
    return a.key == b.key && a.kind == b.kind && a.state == b.state && a.number == b.number;
}

// ---- why a step waits or is left out (for the log)

inline constexpr const char* kNotHere = "our own game is not on that quest";
inline constexpr const char* kNotYet = "our own quest is not that far yet";
inline constexpr const char* kPast = "our own quest is already past it";
inline constexpr const char* kAlreadyOn = "it already happened here";
inline constexpr const char* kStateUnknown = "how far our own quest is has not been seen yet";
inline constexpr const char* kUnderWay = "our own quest is just moving on";
inline constexpr const char* kTwice = "that quest stage runs twice here, and it does not say which one";
inline constexpr const char* kOtherStage = "our game has another quest stage under that number (another game version?)";
inline constexpr const char* kBoss = "it belongs to a boss fight, and each game plays its own";
inline constexpr const char* kFailure = "it was a failure (a death, leaving the area), and those are not shared";
inline constexpr const char* kNoAnswer = "no answer: something it needs is missing here";
inline constexpr const char* kSaidNo = "something it needs is missing here";
inline constexpr const char* kOtherWay = "our own quest went another way first";
inline constexpr const char* kNotMoved = "accepted, but the quest did not move on";
inline constexpr const char* kTooMany = "too many steps were waiting";
inline constexpr const char* kOdd = "its numbers make no sense";
inline constexpr const char* kInScene = "a cutscene is on here";
inline constexpr const char* kOver = "the host is done with that quest, and our own game did not come to it";
inline constexpr const char* kTooFar = "we are not near the other player";
inline constexpr const char* kNoPlace = "where the other player is has not been heard (are they loading?)";

inline constexpr float kNearM = 150.0f;  // like the enemy zone (enemy_zone.h): what a step starts, we are there for

// Why the way to the host keeps a step waiting, or nullptr. `told_m`: to where they say they are. Behind a loading
// screen they say nothing: their copy here (`copy_m`) still stands where they took the step. But it also stays behind
// while they ride, so by the copy alone they are never too far.
inline const char* why_apart(std::optional<float> told_m, std::optional<float> copy_m) {
    if (told_m) return *told_m <= kNearM ? nullptr : kTooFar;
    return copy_m && *copy_m <= kNearM ? nullptr : kNoPlace;
}

struct Note {
    enum class What : uint8_t {
        Sent, NotSent,                             // host
        Waits, Done, Refused, Dropped, Late,       // guest; Late: our stage was already leaving that state
        Elsewhere,                                 // guest, once: our story is at another point
    } what = What::Sent;
    Step step;
    const char* why = "";
};

// ---- our own game's stages

inline constexpr uint32_t kAnswerMs = 8000;  // a request goes in within 3 s and is answered at once

struct Stage {
    uint64_t id = 0;
    uint32_t key = 0, name = 0;
    uint32_t state = kUnknown;    // the server names the first one too, right after the start
    std::set<uint32_t> on;        // the events of that state that are on
    std::vector<uint32_t> path;   // the states that led to it, without the loops
    uint32_t branch_ms = 0;       // a branch was asked for or accepted then,
    uint32_t branch_for = 0;      // and is under way for this long at most: a refusal may have no answer
    uint32_t since_ms = 0;        // in this state since then
    uint32_t born = 0, seen = 0;  // which message started it, and its last sign of life
    uint32_t attempt = 0;         // which message began this try of it: the start, or a failure
    bool busy(uint32_t now_ms) const { return now_ms - branch_ms < branch_for; }
    bool accepted(uint32_t now_ms) const { return busy(now_ms) && branch_for == kMaxTookMs; }
};

struct Stages {
    static constexpr size_t kMax = 512, kMaxPath = 256, kMaxFinished = 4096;
    std::deque<Stage> all;        // in the order they started
    std::set<uint32_t> finished;  // keys of those that came to their end, until they start again
    std::map<uint32_t, uint32_t> named;  // our game's bosses and other named characters -> the stage each came from
    std::set<uint32_t> boss;             // names of the stages that a boss leads
    // Named characters whose load has its stage's name at no known place (4090): their loads, to look for the names of
    // the stages that run when one's AI leads.
    static constexpr size_t kMaxUnread = 64;
    std::map<uint32_t, std::vector<uint8_t>> unread;
    uint32_t count = 0;

    // A character of our game loaded; `stage`: the name of its stage if it is a named one, else 0. `load`: of a named
    // one whose stage cannot be read.
    void loaded(uint32_t actor, uint32_t stage, std::span<const uint8_t> load = {}) {
        unread.erase(actor);
        if (!load.empty()) {
            if (unread.size() >= kMaxUnread) unread.clear();
            unread[actor].assign(load.begin(), load.end());
        }
        if (!stage) return void(named.erase(actor));
        if (named.size() >= kMax) named.clear();
        named[actor] = stage;
    }
    // Its AI is ready for the next boss phase: 118 of the game's 125 boss stages wait for that, and it makes the stage
    // the fight's own. A named guard in the battle of a quest looks the same, but has no phases: that battle is
    // shared. Returns the stage's name if that is new. `found_at`: where in its load that name was, if it was looked for.
    std::optional<uint32_t> ai_leads(uint32_t actor, size_t* found_at = nullptr) {
        if (const auto u = unread.find(actor); u != unread.end()) {
            // The one running stage whose name is in the load (32 bits: by chance next to never); two: neither.
            const std::vector<uint8_t>& load = u->second;
            uint32_t name = 0;
            size_t at = 0;
            bool two = false;
            for (const Stage& s : all) {
                uint8_t bytes[4];
                std::memcpy(bytes, &s.name, 4);
                const auto hit = s.name ? std::search(load.begin(), load.end(), bytes, bytes + 4) : load.end();
                if (hit == load.end()) continue;
                two |= name && name != s.name;
                name = s.name, at = static_cast<size_t>(hit - load.begin());
            }
            if (name && !two) {
                named[actor] = name;
                unread.erase(u);
                if (found_at) *found_at = at;
            }
        }
        const auto it = named.find(actor);
        if (it == named.end() || !boss.insert(it->second).second) return std::nullopt;
        return it->second;
    }

    const Stage* by_id(uint64_t id) const {
        for (const Stage& s : all) {
            if (s.id == id) return &s;
        }
        return nullptr;
    }
    // The running stage a step is about, or why there is none. One the game dropped without a word (a save
    // was loaded) gives way to the next with its key; two that both show signs of life do not.
    const Stage* find(const Step& step, const char*& why) const {
        const Stage* last = nullptr;
        why = kNotHere;
        for (const Stage& s : all) {
            if (s.key != step.key) continue;
            if (s.name != step.name) return why = kOtherStage, nullptr;
            last = &s;
        }
        for (const Stage& s : all) {
            if (last && &s != last && s.key == step.key && s.seen > last->born) return why = kTwice, nullptr;
        }
        return last;
    }

    void apply(const Msg& m, uint32_t now_ms) {
        ++count;
        if (const Stage* s = by_id(m.id); s && m.what == What::Ended && m.a == 0) {
            if (finished.size() >= kMaxFinished) finished.clear();
            finished.insert(s->key);
        }
        if (m.what == What::Start || m.what == What::Ended) {
            std::erase_if(all, [&](const Stage& s) { return s.id == m.id; });
        }
        if (m.what == What::Start && m.key && m.key != kUnknown) {  // no key: a scene not in the game's stage table
            finished.erase(m.key);
            if (all.size() >= kMax) all.pop_front();
            all.push_back({.id = m.id, .key = m.key, .name = m.name, .born = count, .seen = count,
                           .attempt = count});
        }
        for (Stage& s : all) {
            if (s.id != m.id) continue;
            s.seen = count;
            // What is asked or refused while an accepted one is under way changes nothing about that one.
            const bool accepted = s.accepted(now_ms);
            if (m.what == What::AskBranch && !accepted) s.branch_ms = now_ms, s.branch_for = kAnswerMs;
            if (m.what == What::Taken) s.branch_ms = now_ms, s.branch_for = kMaxTookMs;
            if (m.what == What::Moved || m.what == What::Failed || (m.what == What::Refused && !accepted)) s.branch_for = 0;
            if (m.what == What::Failed) s.attempt = count;
            // The server only switches an event of the state the stage is in, so its answer names that too.
            if (m.what == What::Moved || (m.what == What::Event && s.state != m.state)) s.since_ms = now_ms;
            if (m.what == What::Moved || m.what == What::Event) go(s, m.state);
            if (m.what == What::Event && m.a) s.on.insert(m.number);
            if (m.what == What::Event && !m.a) s.on.erase(m.number);
        }
    }
    // Our game stood still for that long, and what goes on by itself in it too.
    void paused(uint32_t ms, uint32_t now_ms) {
        for (Stage& s : all) s.since_ms += std::min(ms, now_ms - s.since_ms);
    }

private:
    static void go(Stage& s, uint32_t to) {
        if (s.state == to) return;
        if (s.state != kUnknown) s.path.push_back(s.state);
        s.path.erase(std::find(s.path.begin(), s.path.end(), to), s.path.end());  // back there: the rest lies ahead
        if (s.path.size() > kMaxPath) s.path.erase(s.path.begin());
        s.state = to;
        s.on.clear();
    }
};

// ---- the host

struct Host {
    static constexpr size_t kMaxWaits = 64, kMaxBook = 256;
    static constexpr uint32_t kAgainMs = 20000;
    // shortcut: a friend whose game or link was gone for longer does the end of that stage alone; until the friend
    // says what arrived, if that ever happens.
    static constexpr uint32_t kEndedMs = 600000;
    struct Wait {
        Step step;
        uint64_t id = 0;
        uint32_t since_ms = 0;  // asked, then accepted
        bool taken = false, done = false;
    };
    struct Kept {
        Step step;
        uint64_t id = 0;
        bool once = false;      // nobody needs it any more, but it is not out yet: this once, and never again
        uint32_t ended_ms = 0;  // its stage came to its end then
    };
    bool on = false;  // we are the host and share: without it the steps are only kept
    uint32_t run = 0, seq = 0, again_ms = 0;
    std::vector<Wait> waits;  // in the order asked
    std::deque<Kept> book;    // the finished steps of the stages that run, or ended lately
    size_t at = 0;            // the next of them to go out
    std::vector<Note> notes;

    // Every message of our own game about its stages, before `stages` takes it in. Requests: only those of
    // the real client, never one the mod put in.
    void on_own(const Msg& m, const Stages& stages, uint32_t now_ms) {
        const auto open = [&](Kind kind) -> Wait* {
            for (Wait& w : waits) {
                if (w.id == m.id && w.step.kind == kind && !w.done &&
                    (kind == Kind::Branch || (w.step.state == m.state && w.step.number == m.number))) {
                    return &w;
                }
            }
            return nullptr;
        };
        const auto drop = [&](const char* why) {
            const Wait* w = open(Kind::Branch);
            if (!w) return;
            notes.push_back({Note::What::NotSent, w->step, why});
            waits.erase(waits.begin() + (w - &waits.front()));
        };
        switch (m.what) {
            case What::AskEvent:
            case What::AskBranch: {
                const bool branch = m.what == What::AskBranch;
                const Stage* s = stages.by_id(m.id);
                // An event switched off is mostly somebody leaving a place: no step of the story.
                if (!s || (!branch && !m.a)) return;
                if (const Wait* w = open(branch ? Kind::Branch : Kind::Event)) {
                    if (!branch || w->taken || w->step.number == m.number) return;  // the first one stands
                    drop(kNoAnswer);
                }
                if (waits.size() >= kMaxWaits) waits.erase(waits.begin());
                waits.push_back({{.kind = branch ? Kind::Branch : Kind::Event, .key = s->key, .name = s->name,
                                  .state = branch ? s->state : m.state, .number = m.number, .attempt = s->attempt,
                                  .a = branch && m.a, .b = branch && m.b},
                                 m.id, now_ms});
                return;
            }
            case What::Event:
                if (Wait* w = open(Kind::Event); w && m.a) w->done = true, settle(w);
                if (!m.a) {  // off again: no longer how things stand there
                    forget([&](const Kept& k) {
                        return k.id == m.id && k.step.kind == Kind::Event && k.step.state == m.state &&
                               k.step.number == m.number;
                    });
                }
                break;
            case What::AskEnd:
                if (Wait* w = open(Kind::Branch)) w->step.ended = true;
                return;
            case What::Taken:
                if (Wait* w = open(Kind::Branch); w && w->step.number == m.number) {
                    w->taken = true, w->since_ms = now_ms;
                    const Stage* s = stages.by_id(m.id);
                    if (s) w->step.stayed_ms = std::min(now_ms - s->since_ms, kMaxStayedMs);
                    settle(w);
                }
                return;
            case What::Moved:
            case What::Ended: {
                // Accepted is not enough: a failure is accepted too, and says so only now.
                Wait* w = open(Kind::Branch);
                if (w && w->taken && (m.what == What::Ended ? m.a == 0 : w->step.number == m.number)) {
                    w->done = true, w->step.took_ms = std::min(now_ms - w->since_ms, kMaxTookMs);
                } else {
                    drop(kOtherWay);
                }
                break;
            }
            case What::Refused: drop(kSaidNo); break;
            case What::NoWait: return;
            case What::Failed: drop(kFailure); break;
            case What::Start:  // it begins again, from the start or from a save: only what comes now counts
                forget([&](const Kept& k) { return k.step.key == m.key; });
                return;
        }
        release(stages, now_ms);
        if (m.what == What::Ended && m.a) {  // broken off: it leads nowhere
            forget([&](const Kept& k) { return k.id == m.id; });
        } else if (m.what == What::Ended) {
            for (Kept& k : book) {
                if (k.id == m.id) k.ended_ms = std::max(now_ms, 1u);
            }
        }
        // Back in a state it was in before: the steps since then lead round to here. Sent again later, they would
        // take a guest who is here already back and round once more.
        if (const Stage* s = stages.by_id(m.id); s && m.what == What::Moved && s->state != m.state) {
            bool since = false;
            forget([&](const Kept& k) { return k.id == m.id && (since |= k.step.state == m.state); });
        }
    }
    void tick(const Stages& stages, uint32_t now_ms) {
        std::erase_if(waits, [&](const Wait& w) {
            if (w.done || now_ms - w.since_ms < (w.taken ? kMaxTookMs : kAnswerMs)) return false;
            if (w.step.kind == Kind::Branch) {
                notes.push_back({Note::What::NotSent, w.step, w.taken ? kNotMoved : kNoAnswer});
            }
            return true;
        });
        release(stages, now_ms);
        for (size_t i = 0; i < book.size();) {
            const Kept& k = book[i];
            if (stages.boss.contains(k.step.name) || (k.ended_ms && now_ms - k.ended_ms >= kEndedMs)) erase(i);
            else ++i;
        }
        if (at >= book.size() && now_ms - again_ms >= kAgainMs) at = 0, again_ms = now_ms;
    }
    std::optional<std::vector<uint8_t>> take() {
        if (at >= book.size()) return std::nullopt;
        Step s = book[at].step;
        s.over = book[at].ended_ms != 0;
        if (book[at].once) book.erase(book.begin() + at);
        else ++at;
        return encode(s);
    }
    // Sharing stopped: all of it goes out when it starts again.
    void stop() {
        on = false, at = 0;
        forget([](const Kept& k) { return k.once; });
    }

private:
    void erase(size_t i) {
        book.erase(book.begin() + i);
        if (i < at) --at;
    }
    template <class F>
    void forget(F gone) {
        for (size_t i = 0; i < book.size();) {
            if (!gone(book[i])) ++i;
            else if (on && i >= at) book[i++].once = true;
            else erase(i);
        }
    }
    // Our server answers in the order asked: an event before this one that got no answer was refused.
    void settle(const Wait* answered) {
        const size_t end = answered - waits.data();
        const uint64_t id = answered->id;
        for (size_t i = end; i-- > 0;) {
            const Wait& w = waits[i];
            if (w.id == id && !w.done && w.step.kind == Kind::Event) waits.erase(waits.begin() + i);
        }
    }
    // What is done goes out, but the steps of one stage in the order they were asked.
    void release(const Stages& stages, uint32_t now_ms) {
        for (size_t i = 0; i < waits.size();) {
            const auto same = [&](const Wait& w) { return w.id == waits[i].id; };
            if (!waits[i].done || std::any_of(waits.begin(), waits.begin() + i, same)) {
                ++i;
                continue;
            }
            Step s = waits[i].step;
            const uint64_t id = waits[i].id;
            waits.erase(waits.begin() + i);
            const char* twice = nullptr;
            stages.find(s, twice);
            s.run = run = run ? run : now_ms | 1;
            s.seq = seq + 1;
            const char* why = s.state == kUnknown              ? kStateUnknown
                              : stages.boss.contains(s.name) ? kBoss
                              : twice == kTwice              ? kTwice
                              : !decode(encode(s))           ? kOdd
                                                             : nullptr;
            notes.push_back({why ? Note::What::NotSent : Note::What::Sent, s, why ? why : ""});
            if (why) continue;
            ++seq;
            // A lap of a stage that goes round in one state (12-31: three of them, 9 steps every 17 s) replaces the
            // one before: kept all, they would fill the book, and the oldest, real steps would make room for them.
            // shortcut: one lap is kept, so a quest that counts by looping loses laps for a guest who was not there
            // or lost the link; keep a count of the laps if such a quest shows up.
            for (size_t k = 0; k < book.size(); ++k) {
                if (book[k].once || book[k].id != id || !same_request(book[k].step, s)) continue;  // once: still owed
                erase(k);
                break;
            }
            if (book.size() >= kMaxBook) {  // one of a stage that is over first
                const auto ended = std::find_if(book.begin(), book.end(), [](const Kept& k) { return k.ended_ms != 0; });
                erase(ended == book.end() ? 0 : ended - book.begin());
            }
            book.push_back({s, id});
        }
    }
};

// ---- the guest

struct Guest {
    static constexpr size_t kMaxQueue = 256, kMaxPerSecond = 8, kMaxKnown = 4096, kMaxWays = 256;
    // A branch request does not say which state it is meant for: one that goes in just as our own client moves
    // the stage on would be taken for a branch of the next state. So a branch must fit this long first: what
    // both games come to at about the same time is past by then.
    static constexpr uint32_t kSettleMs = 1000;
    // And a state may be left by itself (the end of a talk, a timer): in our game as long after we came there as in
    // the host's. Ours goes first then, and the player sees what there is to choose for as long as the host did.
    // shortcut: 30 s are enough for that, or the way back to a host who is far ahead would take for ever; what lasts
    // longer is cut short then, until the host can tell what went on by itself.
    static constexpr uint32_t kOursFirstMs = 1500;   // the two games may differ by this much
    static constexpr uint32_t kLongStayMs = 30000;
    static constexpr uint32_t kGoesInMs = 5000;      // ours must have gone in this long before our client may ask
    static constexpr uint32_t kFollowsMs = 10000;    // what begins this soon after a step of theirs comes from it
    static constexpr uint32_t kElsewhereMs = 30000;  // near the host this long, and their step still does not fit
    static constexpr uint32_t kUnheardMs = 120000;   // the host sends what still counts every kAgainMs
    static constexpr uint32_t kEndMarginMs = 2000;   // our own client may end a branch's wait itself
    static constexpr uint32_t kMovedMs = kMaxTookMs + 60000;  // accepted, and nothing happened for this long
    struct Queued {
        Step step;
        uint32_t heard_ms = 0;       // the host last sent it, or our own quest was on its way there (0: just now)
        uint32_t waited_ms = 0;      // while nothing else held it up
        uint32_t fits_ms = 0;        // for how long our stage has been in its state
        const char* told = nullptr;  // what the log already says it waits for
    };
    struct Asked {
        Step step;
        uint64_t id = 0;
        uint32_t since_ms = 0;  // asked, then accepted
        bool in = false;        // it went in: one that finds no packet of our client to go with never does
        bool taken = false;
        bool ended = false;     // our own client ended its wait
        bool end_now = false;   // end it without waiting as long as the host's game did
        bool end_sent = false;  // we asked to end it, at:
        uint32_t end_ms = 0;
        bool needs_end() const { return !ended && (step.a || step.b || step.ended); }
        bool is(const Msg& m) const {
            const bool branch = step.kind == Kind::Branch;
            return id == m.id && m.what == (branch ? What::AskBranch : What::AskEvent) && step.number == m.number &&
                   (branch || step.state == m.state);
        }
    };
    // A way our own stage took out of a state, by our own play or by a step of theirs.
    struct Way {
        uint32_t key = 0, state = 0, number = 0;  // kUnknown: the one that ended it
        uint32_t told = 0;  // the host's step of it (seq), once that came
        bool back = false;  // our stage came to that state again since
    };
    struct Theirs {
        uint32_t last = 0;     // their last step of that stage (seq),
        uint32_t attempt = 0;  // and in which try of it
        uint32_t ended = 0;    // the last step of a round of it that they finished
    };
    uint32_t run = 0, last_ms = 0;
    uint32_t followed_ms = 0;            // our story last moved along with theirs then
    bool heard = false;                  // from the host, since sharing began: it may be another one than before
    bool elsewhere = false;              // that was said already, or shown to be wrong
    std::map<uint32_t, uint32_t> known;  // seq -> stage key of what came already: waiting, asked or left out
    std::map<uint32_t, uint32_t> round;  // stage key -> the host's steps of it up to this seq are not for our round
    std::map<uint32_t, Theirs> theirs;   // stage key -> what the host said of it
    std::set<uint32_t> broken;           // keys of the stages that broke off here with a step of theirs known
    std::set<uint32_t> undone;           // of those that ended here before a save was loaded: it may not know of that
    std::map<uint32_t, uint32_t> left_in;  // those that failed, broke off or start anew -> the state they were in
    // The last ones: in a quest that goes round, where we are tells too little.
    // shortcut: a stage that loops adds one every lap (12-31: every 17 s), so after some 70 minutes the oldest, also
    // of other quests, make room; thin out the laps if a session gets that far.
    std::deque<Way> ways;
    std::deque<Queued> queue;            // in the host's order
    std::vector<Asked> asked;            // each only once: refused or not answered, it is not repeated
    std::deque<uint32_t> recent;
    std::vector<Note> notes;

    void on_step(const Step& s) {
        if (s.run != run) {  // the host's game began again: what came before is over
            queue.clear(), known.clear(), round.clear(), theirs.clear();
            untell([](const Way&) { return true; });
            run = s.run;
        }
        heard = true;
        if (theirs.size() >= kMaxKnown) theirs.clear();
        Theirs& host = theirs[s.key];
        if (s.over) host.ended = std::max(host.ended, s.seq);
        if (last_round(s)) return void(std::erase_if(queue, [&](const Queued& q) { return q.step.seq == s.seq; }));
        for (Queued& q : queue) {
            if (q.step.seq == s.seq) q.heard_ms = 0;
            if (q.step.key == s.key && q.step.seq <= s.seq) q.step.over |= s.over;  // the end of all of them
        }
        if (known.size() >= kMaxKnown) unknow([](uint32_t) { return true; });
        if (!known.emplace(s.seq, s.key).second) return;
        // They went back in it, and may do again what our own game is past.
        if (host.attempt != s.attempt && host.last > host.ended) untell([&](const Way& w) { return w.key == s.key; });
        host.attempt = s.attempt, host.last = std::max(host.last, s.seq);
        if (!went(s)) enqueue(s);
    }

    // Every message of our own game about its stages, before `stages` takes it in. Requests: only our client's own.
    // `from_save`: a save was loaded just now, and what starts may come from it.
    void on_own(const Msg& m, const Stages& stages, uint32_t now_ms, bool from_save = false) {
        const Stage* const stage = stages.by_id(m.id);
        if (m.what == What::Start) {
            const auto t = theirs.find(m.key);
            const uint32_t ended = t == theirs.end() ? 0 : t->second.ended;
            const bool again = stages.finished.contains(m.key);
            const auto old = std::find_if(stages.all.rbegin(), stages.all.rend(),
                                          [&](const Stage& s) { return s.key == m.key; });
            // Another round of what came to its end here, or something new that our player began, like a talk: what the
            // host has finished of it was another time, and must not be chosen for them now. But one of a save, one that
            // broke off with theirs or never ended, and one that a step of theirs led to: there we are on the way after
            // them.
            const bool follows = from_save || broken.contains(m.key) || old != stages.all.rend() ||
                                 (followed_ms && now_ms - followed_ms < kFollowsMs) ||
                                 std::any_of(asked.begin(), asked.end(), [](const Asked& a) { return a.taken; });
            if (ended && (again || !follows)) round[m.key] = ended;
            broken.erase(m.key);
            // They are still in the round that we finished, or in this one already: what we know of it stays.
            if (from_save) undone.insert(stages.finished.begin(), stages.finished.end());
            const bool they_go_on = again && !undone.erase(m.key) &&
                                    std::any_of(known.begin(), known.end(), [&](const auto& k) {
                                        return k.second == m.key && k.first > ended;
                                    });
            // Nor what waited while the link was gone for long: tick() was not there to leave it out.
            std::erase_if(queue, [&](const Queued& q) {
                return q.step.key == m.key && (last_round(q.step) || (they_go_on && !another_round(q.step)) ||
                                               (q.heard_ms && now_ms - q.heard_ms >= kUnheardMs));
            });
            // It begins again here (an older save, another try): so may the host's steps of it, when they come again.
            if (!they_go_on) unknow([&](uint32_t key) { return key == m.key; });
            if (!again || from_save) {
                if (old != stages.all.rend()) left_in[m.key] = old->state;
                else left_in.emplace(m.key, kUnknown);
            } else if (!they_go_on) std::erase_if(ways, [&](const Way& w) { return w.key == m.key; });
        }
        if (stage && (m.what == What::Failed || (m.what == What::Ended && m.a))) left_in[stage->key] = stage->state;
        if (stage && m.what == What::Ended && m.a &&
            std::any_of(known.begin(), known.end(), [&](const auto& k) { return k.second == stage->key; })) {
            broken.insert(stage->key);
        }
        if (stage && (m.what == What::Moved || (m.what == What::Ended && !m.a))) {
            if (stage->accepted(now_ms)) left(*stage, m.what == What::Moved ? m.number : kUnknown, now_ms);
            // It goes on here after a failure or from a save: what we did since we were here last is undone.
            const auto was = left_in.find(stage->key);
            if (m.what == What::Moved && was != left_in.end()) {
                const auto ours = [&](const Way& w) { return w.key == stage->key; };
                const bool there = was->second == m.state;
                const auto out = std::find_if(ways.rbegin(), ways.rend(),
                                              [&](const Way& w) { return !there && ours(w) && w.state == m.state; });
                if (out != ways.rend()) ways.erase(std::remove_if(std::prev(out.base()), ways.end(), ours), ways.end());
                // And the rest is not: the host's steps of it are done here when they come again.
                for (const Way& w : ways) {
                    if (ours(w) && w.told && (there || out != ways.rend())) known.emplace(w.told, w.key);
                }
            }
            if (was != left_in.end()) left_in.erase(was);
            for (Way& w : ways) w.back |= m.what == What::Moved && w.key == stage->key && w.state == m.state;
        }
        std::erase_if(asked, [&](Asked& a) {
            if (a.id != m.id) return false;
            const bool branch = a.step.kind == Kind::Branch;
            const auto over = [&](bool done, const char* why) {
                elsewhere |= done && branch;  // our story moves along with theirs
                if (done && branch) followed_ms = std::max(now_ms, 1u);
                notes.push_back({done ? Note::What::Done : Note::What::Refused, a.step, why});
                return true;
            };
            const bool same = m.number == a.step.number;
            switch (m.what) {
                case What::Event: return !branch && m.a && m.state == a.step.state && same && over(true, "");
                case What::Taken:
                    if (branch && same && !a.taken) a.in = a.taken = true, a.since_ms = now_ms;
                    return false;
                case What::AskEnd: a.ended |= a.taken; return false;
                case What::Moved:
                    if (!branch || a.taken || (a.in && same)) return over(branch && same, kOtherWay);
                    // Ours has no answer yet, and may now be accepted for the new state: then its wait is ours to end.
                    if (a.in && !a.end_now) notes.push_back({Note::What::Late, a.step, ""});
                    return false;
                case What::Ended: return over(branch && a.taken && m.a == 0, kOtherWay);
                case What::Failed: return branch && a.in && over(false, kFailure);
                // Before ours went in, or once it was accepted, it is about something our own client asked for.
                case What::Refused: return branch && a.in && !a.taken && over(false, kSaidNo);
                case What::NoWait: return a.end_sent && over(false, a.taken ? kNotMoved : kNoAnswer);
                default: return false;
            }
        });
    }

    // Every loop, before next(). `blocked`: why nothing may be asked just now, or nullptr.
    void tick(const Stages& stages, const char* blocked, uint32_t now_ms) {
        const uint32_t dt = last_ms ? std::min(now_ms - last_ms, 1000u) : 0;
        last_ms = now_ms;
        for (size_t i = 0; i < asked.size();) {
            Asked& a = asked[i];
            // It may have been accepted, and we could not read that: then it waits.
            if (a.in && !a.taken && a.needs_end() && now_ms - a.since_ms >= kAnswerMs) a.end_now = true;
            if (now_ms - a.since_ms < (a.in && (a.taken || a.end_now) ? kMovedMs : kAnswerMs)) {
                ++i;
                continue;
            }
            const Asked old = a;
            asked.erase(asked.begin() + i);
            if (old.in) notes.push_back({Note::What::Refused, old.step, old.taken ? kNotMoved : kNoAnswer});
            else ask_again(old.step);  // it never went in, and no longer can
        }
        if (!heard) return;  // what waits may be another host's, or of a game of theirs that is gone: not a word of it
        collapse(stages);
        // Once a step before it waits for a stage our game is on, that may lead to this one.
        // shortcut: also when our quest went another way there, and then this one is kept for as long; until a friend
        // tells of steps of long ago that happened by themselves.
        bool leads = !asked.empty(), fits = false;
        for (size_t i = 0; i < queue.size();) {
            Queued& q = queue[i];
            const Judged j = judge(i, stages, now_ms);
            q.fits_ms = j.verdict == Verdict::Ask && !blocked ? q.fits_ms + dt : 0;
            fits |= j.verdict == Verdict::Ask;
            const bool off = j.why == kNotHere || j.verdict == Verdict::Drop;
            leads |= !off && (j.id || *j.why);
            if (leads || !q.heard_ms) q.heard_ms = std::max(now_ms, 1u);
            if (off && now_ms - q.heard_ms >= kUnheardMs) {  // or it would happen by itself once we come to that quest
                notes.push_back({Note::What::Dropped, q.step, j.verdict == Verdict::Drop ? j.why : kOver});
                known.erase(q.step.seq);
                queue.erase(queue.begin() + i);
                continue;
            }
            if (blocked) {
                // The only thing in its way. But a way our own game has gone before is no reason to send the player
                // over (12-31: "go to them" for a lap of a stage that goes round).
                if (j.verdict == Verdict::Ask && !(blocked == kTooFar && gone_before(q.step))) tell(q, blocked);
                ++i;
                continue;
            }
            if (j.verdict == Verdict::Drop) {
                notes.push_back({Note::What::Dropped, q.step, j.why});
                queue.erase(queue.begin() + i);
                continue;
            }
            q.waited_ms += dt;
            if (j.verdict == Verdict::Wait && *j.why && q.waited_ms >= 1000) tell(q, j.why);
            // Not of a quest the host is done with: ours may be too, in a game before this one. Nor while a step of
            // theirs is under way here, or about to be.
            // Only the first step of a stage is given a reason: an event speaks for a branch that waits behind it.
            if (!elsewhere && !fits && asked.empty() && !q.step.over && q.waited_ms >= kElsewhereMs &&
                (j.why == kNotHere || j.why == kNotYet) &&
                std::any_of(queue.begin() + i, queue.end(), [&](const Queued& o) {
                    return o.step.key == q.step.key && o.step.kind == Kind::Branch;
                })) {
                elsewhere = true;
                notes.push_back({Note::What::Elsewhere, q.step, j.why});
            }
            ++i;
        }
    }

    // What to ask our own server now, one at a time; not_sent() if it could not go in.
    std::optional<Msg> next(const Stages& stages, const char* blocked, uint32_t now_ms) {
        if (const auto end = next_end(stages, now_ms, blocked == kInScene)) return end;
        while (!recent.empty() && now_ms - recent.front() >= 1000) recent.pop_front();
        if (blocked || !heard || recent.size() >= kMaxPerSecond) return std::nullopt;
        for (size_t i = 0; i < queue.size(); ++i) {
            const Judged j = judge(i, stages, now_ms);
            const Step s = queue[i].step;
            if (j.verdict != Verdict::Ask) continue;
            if (s.kind == Kind::Branch &&
                (queue[i].fits_ms < kSettleMs || !ours_had_time(s, now_ms - stages.by_id(j.id)->since_ms))) {
                continue;
            }
            queue.erase(queue.begin() + i);
            asked.push_back({s, j.id, now_ms});
            recent.push_back(now_ms);
            if (s.kind == Kind::Event) {
                return Msg{.what = What::AskEvent, .id = j.id, .state = s.state, .number = s.number, .a = 1};
            }
            return Msg{.what = What::AskBranch, .id = j.id, .number = s.number, .a = s.a, .b = s.b};
        }
        return std::nullopt;
    }
    void not_sent(const Msg& m) {
        for (size_t i = 0; i < asked.size(); ++i) {
            Asked& a = asked[i];
            if (m.what == What::AskEnd && a.id == m.id) a.end_sent = false;
            if (a.in || !a.is(m)) continue;
            const Step s = a.step;
            asked.erase(asked.begin() + i);
            return ask_again(s);
        }
    }

    // A branch may wait for the client to say "go on" (its cutscene is over). Ours never asked for it, so it
    // does not say so, and the quest would stay put: then we do, once it took as long as in the host's game
    // and no cutscene is on here (one that seems never to end holds it up for kMaxTookMs). Again and again,
    // until the stage moves or the server says that nothing waits: our request may be lost on its way in, and
    // the server passes over one that comes during some cutscenes.
    std::optional<Msg> next_end(const Stages& stages, uint32_t now_ms, bool in_scene = false) {
        for (Asked& a : asked) {
            const uint32_t age = now_ms - a.since_ms, took = in_scene ? kMaxTookMs : a.step.took_ms;
            const bool due = a.end_now || (a.taken && age >= took + kEndMarginMs);
            if (!due || !a.in || !a.needs_end() || age >= kMovedMs || (a.end_sent && now_ms - a.end_ms < kAnswerMs)) continue;
            // What waits there then is our own client's: ours was not accepted.
            if (const Stage* stage = stages.by_id(a.id); !a.taken && stage && stage->busy(now_ms)) continue;
            a.end_sent = true, a.end_ms = now_ms;
            return Msg{.what = What::AskEnd, .id = a.id};
        }
        return std::nullopt;
    }
    // A request of ours went in just now. A branch whose stage left that state meanwhile may count for the
    // next one: nothing can be done about it any more, but the log must say so.
    void went_in(const Msg& m, const Stages& stages, uint32_t now_ms) {
        const Stage* stage = stages.by_id(m.id);
        for (Asked& a : asked) {
            if (a.in || !a.is(m)) continue;
            a.in = true;
            if (a.step.kind == Kind::Branch && (!stage || stage->busy(now_ms) || stage->state != a.step.state)) {
                notes.push_back({Note::What::Late, a.step, ""});
            }
            return;
        }
    }
    // Sharing stopped: nothing more is asked, and what may wait for us is ended (next_end). What has not gone in
    // yet still may, and counts until it no longer can. What waits comes again, as far as it still counts by then (the
    // host may go back meanwhile); but not of a stage that ended long ago at the host: that stays.
    void stop() {
        for (Queued& q : queue) {
            q.waited_ms = q.fits_ms = 0, q.told = nullptr;
            if (!q.step.over) known.erase(q.step.seq);
        }
        std::erase_if(queue, [](const Queued& q) { return !q.step.over; });
        heard = elsewhere = false;
        std::erase_if(asked, [](Asked& a) { return a.end_now = a.needs_end(), a.in && !a.end_now; });
    }

private:
    enum class Verdict { Ask, Wait, Drop };
    struct Judged {
        Verdict verdict = Verdict::Wait;
        const char* why = "";
        uint64_t id = 0;
    };
    Judged judge(size_t i, const Stages& stages, uint32_t now_ms) const {
        const Step& s = queue[i].step;
        for (size_t k = 0; k < i; ++k) {
            if (queue[k].step.key == s.key) return {};  // after the ones before it (they say why)
        }
        if (stages.boss.contains(s.name)) return {Verdict::Drop, kBoss};
        const char* why = nullptr;
        const Stage* stage = stages.find(s, why);
        if (!stage && why == kNotHere && stages.finished.contains(s.key) && !another_round(s)) {
            return {Verdict::Drop, kPast};
        }
        if (!stage) return {why == kNotHere ? Verdict::Wait : Verdict::Drop, why};
        if (stage->state == kUnknown) return {Verdict::Wait, kStateUnknown};
        // First of all what is under way: until that is settled, where our stage is says nothing about this step.
        // Also an event that has not gone in yet: it may be lost, and then this one would overtake it.
        const bool ours = std::any_of(asked.begin(), asked.end(), [&](const Asked& a) {
            return a.id == stage->id && (a.step.kind == Kind::Branch || !a.in);
        });
        if (ours || stage->busy(now_ms)) return {Verdict::Wait, kUnderWay};
        if (stage->state != s.state) {
            // Past it: we were there, or the host was here only later.
            const bool past = std::find(stage->path.begin(), stage->path.end(), s.state) != stage->path.end() ||
                              std::any_of(queue.begin() + i + 1, queue.end(), [&](const Queued& q) {
                                  return q.step.key == s.key && q.step.state == stage->state;
                              });
            return past ? Judged{Verdict::Drop, kPast} : Judged{Verdict::Wait, kNotYet};
        }
        if (s.kind == Kind::Event && stage->on.contains(s.number)) return {Verdict::Drop, kAlreadyOn};
        return {Verdict::Ask, "", stage->id};
    }
    // Our own client could have gone on from there by now, if it does so by itself, and will not just as ours goes in.
    static bool ours_had_time(const Step& s, uint32_t here_ms) {
        return here_ms >= s.stayed_ms + kOursFirstMs || (here_ms >= kLongStayMs && here_ms + kGoesInMs <= s.stayed_ms);
    }
    bool gone_before(const Step& s) const {
        return s.kind == Kind::Branch && std::any_of(ways.begin(), ways.end(), [&](const Way& w) {
            return w.key == s.key && w.state == s.state && w.number == s.number;
        });
    }
    bool last_round(const Step& s) const {
        const auto it = round.find(s.key);
        return it != round.end() && s.seq <= it->second;
    }
    // The host finished that stage and began it once more.
    bool another_round(const Step& s) const {
        const auto it = theirs.find(s.key);
        return it != theirs.end() && it->second.ended && s.seq > it->second.ended;
    }

    // Our stage goes on. The host's step out of that state, the same way or another, is behind us then; if it has not
    // come yet, it will be (went).
    void left(const Stage& stage, uint32_t number, uint32_t now_ms) {
        const auto there = [&](const Step& s) {
            return s.kind == Kind::Branch && s.key == stage.key && s.state == stage.state;
        };
        uint32_t told = 0;
        for (const Asked& a : asked) {
            if (a.in && there(a.step)) told = a.step.seq;
        }
        if (!told) {
            auto q = std::find_if(queue.begin(), queue.end(),
                                  [&](const Queued& o) { return there(o.step) && o.step.number == number; });
            if (q == queue.end()) {
                q = std::find_if(queue.begin(), queue.end(), [&](const Queued& o) { return there(o.step); });
            }
            if (q != queue.end()) {
                told = q->step.seq, followed_ms = std::max(now_ms, 1u);
                past(Step(q->step), q - queue.begin() + 1);
            }
        }
        if (ways.size() >= kMaxWays) ways.pop_front();
        ways.push_back({stage.key, stage.state, number, told});
    }
    // Our own game went that way already, or left that state another way and has not come back: not for us any more.
    bool went(const Step& s) {
        const auto find = [&](auto fits) {
            return std::find_if(ways.begin(), ways.end(), [&](const Way& w) {
                return !w.told && w.key == s.key && w.state == s.state && fits(w);
            });
        };
        const bool branch = s.kind == Kind::Branch;
        auto way = find([&](const Way& w) { return branch && (w.number == s.number || w.number == kUnknown); });
        if (way == ways.end()) way = find([](const Way& w) { return !w.back; });
        if (way == ways.end()) return false;
        if (branch) way->told = s.seq;
        past(s, queue.size());
        notes.push_back({Note::What::Dropped, s, kPast});
        return true;
    }
    // This step is behind us, and so are the ones of its stage before it, among the first `places` that wait. By seq
    // alone, a lap that collapse() moved up would take along what waits behind it and was never done here.
    // shortcut: a guest who only gets the host's book has the newest lap behind such an event (Host::release), and our
    // own lap still leaves it out: we do it alone then. Sending the lap's first seq along would tell.
    void past(const Step& s, size_t places) {
        const auto end = queue.begin() + places;
        queue.erase(std::remove_if(queue.begin(), end,
                                   [&](const Queued& q) {
                                       if (q.step.key != s.key || q.step.seq > s.seq) return false;
                                       notes.push_back({Note::What::Dropped, q.step, kPast});
                                       return true;
                                   }),
                    end);
    }
    template <class F>
    void untell(F which) {
        for (Way& w : ways) {
            if (which(w)) w.told = 0;
        }
    }
    // While our game is not on a quest, the laps of its loops do not pile up here (Host::release): of each request
    // the newest waits, in the first one's place. On the quest, every lap leads us on, and none is left out.
    // Only laps of one stay in that state: merged across a way out and back, the lap after it would be asked before the
    // way out.
    void collapse(const Stages& stages) {
        for (size_t i = 0; i < queue.size(); ++i) {
            const char* why = nullptr;
            if (stages.find(queue[i].step, why) || why != kNotHere) continue;
            for (size_t k = i + 1; k < queue.size();) {
                if (queue[k].step.key == queue[i].step.key && queue[k].step.state != queue[i].step.state) break;
                if (!same_request(queue[i].step, queue[k].step)) {
                    ++k;
                    continue;
                }
                queue[i].step = queue[k].step, queue[i].heard_ms = queue[k].heard_ms;
                queue.erase(queue.begin() + k);
            }
        }
    }
    // `back`: next() took it, as the first of its stage, and it goes there again: by its seq, a lap that collapse()
    // moved up would end up behind what it was ahead of.
    void enqueue(const Step& s, bool back = false) {
        if (queue.size() >= kMaxQueue) {
            notes.push_back({Note::What::Dropped, queue.front().step, kTooMany});
            queue.pop_front();
        }
        const auto later = [&](const Queued& q) { return q.step.seq > s.seq || (back && q.step.key == s.key); };
        queue.insert(std::find_if(queue.begin(), queue.end(), later), {s});
    }
    void ask_again(const Step& s) {
        const auto same = [&](const Queued& q) { return q.step.seq == s.seq; };
        if (s.run == run && std::none_of(queue.begin(), queue.end(), same)) enqueue(s, true);
    }
    // What the host sends again counts as new, but not what is still waiting.
    template <class F>
    void unknow(F gone) {
        std::erase_if(known, [&](const auto& k) {
            return gone(k.second) && std::none_of(queue.begin(), queue.end(),
                                                  [&](const Queued& q) { return q.step.seq == k.first; });
        });
    }
    void tell(Queued& q, const char* why) {
        if (q.told == why) return;
        q.told = why;
        notes.push_back({Note::What::Waits, q.step, why});
    }
};

}  // namespace cdmp::story
