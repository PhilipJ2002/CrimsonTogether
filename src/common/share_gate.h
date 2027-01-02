#pragma once
// "Share quests and boss fights" ([coop] share_story, off by default). It lets
// the other player's progress into our save, so it only runs while BOTH
// players ticked the box in the launcher AND both saves were backed up in this
// game session. Anything else means off: an older build that never answers, a
// malformed answer, a backup that failed, a lost link.
//
// Wire (RelKind::Share, reliable): u8 flags. Pure logic, unit-tested.

#include <cstdint>
#include <optional>
#include <vector>

namespace cdmp {

struct ShareGate {
    enum Flags : uint8_t { kWants = 1, kBackedUp = 2, kReady = kWants | kBackedUp, kBackupFailed = 4 };
    enum class Backup { Pending, Done, Failed };
    // What the player is told.
    enum class State { Off, OnlyThem, NoAnswer, OnlyMe, BackupFailed, TheirBackupFailed, BackingUp, Sharing };
    static constexpr uint32_t kAgainMs = 10000;  // our answer again, in case the first came too early for them
    static constexpr uint32_t kAnswerMs = 5000;  // how long theirs may take before the player hears about it

    bool mine = false;                // our box
    Backup backup = Backup::Pending;  // our save, this game session
    std::optional<uint8_t> theirs;    // their last answer on this connection (nullopt: none yet)
    std::optional<uint8_t> sent;      // our last answer on this connection
    uint32_t sent_ms = 0;
    uint32_t linked_ms = 0;

    uint8_t flags() const {
        return static_cast<uint8_t>((mine ? kWants : 0) | (backup == Backup::Done     ? kBackedUp
                                                           : backup == Backup::Failed ? kBackupFailed
                                                                                      : 0));
    }
    std::vector<uint8_t> encode() const { return {flags()}; }
    // A malformed answer counts as "no".
    void on_message(const std::vector<uint8_t>& b) {
        theirs = b.size() == 1 && b[0] <= (kWants | kBackupFailed) ? b[0] : uint8_t{0};
    }
    // Another connection, or none: what either side said before it is void.
    void on_link(uint32_t now_ms) {
        theirs.reset();
        sent.reset();
        linked_ms = now_ms;
    }
    bool answer_due(uint32_t now_ms) const { return sent != flags() || (mine && now_ms - sent_ms >= kAgainMs); }
    void on_sent(uint32_t now_ms) {
        sent = flags();
        sent_ms = now_ms;
    }
    State state() const {
        if (!mine) return theirs && (*theirs & kWants) ? State::OnlyThem : State::Off;
        if (backup == Backup::Failed) return State::BackupFailed;
        if (!theirs) return State::NoAnswer;
        if (!(*theirs & kWants)) return State::OnlyMe;
        if (*theirs & kBackupFailed) return State::TheirBackupFailed;
        // Our own yes goes first: what we send while sharing then always finds them sharing too.
        return flags() == kReady && sent == kReady && *theirs == kReady ? State::Sharing : State::BackingUp;
    }
    // The same for the player's eyes: a fresh connection is not "no answer" yet.
    State shown(uint32_t now_ms) const {
        const State s = state();
        return s == State::NoAnswer && now_ms - linked_ms < kAnswerMs ? State::Off : s;
    }
};

}  // namespace cdmp
