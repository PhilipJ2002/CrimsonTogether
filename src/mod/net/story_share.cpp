#include "mod/net/story_share.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <format>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include "common/clock.h"
#include "common/enemy_load.h"
#include "common/journal.h"
#include "common/story_steps.h"
#include "mod/game/actor_lookup.h"
#include "mod/game/offsets.h"
#include "mod/log.h"
#include "mod/net/boss_share.h"
#include "mod/net/enemy_relay.h"
#include "mod/net/local_capture.h"
#include "mod/net/player_hits.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/share_state.h"
#include "mod/net/troc_sniffer.h"
#include "mod/render/hud.h"

namespace cdmp::net {
namespace {

namespace off = cdmp::game::build_4090;

using Bytes = std::vector<uint8_t>;
using story::What;
using NoteWhat = story::Note::What;

// Their layouts: story::read.
constexpr uint16_t kOpPrepareSequencerAck = 2379;
constexpr uint16_t kOpUpdateStageChartEventReq = 2397;  // 4090
constexpr uint16_t kOpUpdateStageChartEventAck = 2548;
constexpr uint16_t kOpStageBranchStateReq = 2426;
constexpr uint16_t kOpStageBranchStateDelayEndReq = 2097;
constexpr uint16_t kOpStageOnBranchEventAck = 2686;
constexpr uint16_t kOpStageBranchStateAck = 2602;
constexpr uint16_t kOpStageBranchStateNak = 2427;
constexpr uint16_t kOpStageBranchStateFailAck = 3080;
constexpr uint16_t kOpSequencerStageFailAck = 3105;
constexpr uint16_t kOpDeleteSequencerAck = 3096;
constexpr uint16_t kOpSetNextBranchTypeFromAIReq = 2140;  // u32 actor | u8 what its AI is ready for:
constexpr uint8_t kAiBossPhase = 3;  // (others: a skill, to begin again, to run away..., which is no boss's alone)
constexpr uint16_t kOpLogoutCharacterToFieldServerAck = 2931;  // on the way to the title screen
constexpr uint16_t kOpLoadingCompleteAck = 2471;

constexpr uint32_t kTickMs = 100;     // the queue is gone through this often, not every loop
constexpr uint32_t kSeenAgainMs = 10000;  // ours comes by the observer within 3 s, or never went in
constexpr uint32_t kFromSaveMs = 60000;   // after that loading the save's own quests have started

std::optional<What> what_is(uint16_t op) {
    switch (op) {
        case kOpPrepareSequencerAck: return What::Start;
        case kOpUpdateStageChartEventReq: return What::AskEvent;
        case kOpUpdateStageChartEventAck: return What::Event;
        case kOpStageBranchStateReq: return What::AskBranch;
        case kOpStageBranchStateDelayEndReq: return What::AskEnd;
        case kOpStageOnBranchEventAck: return What::Taken;
        case kOpStageBranchStateAck: return What::Moved;
        case kOpStageBranchStateNak: return What::Refused;
        case kOpStageBranchStateFailAck: return What::NoWait;
        case kOpSequencerStageFailAck: return What::Failed;
        case kOpDeleteSequencerAck: return What::Ended;
        default: return std::nullopt;
    }
}

struct Injected {
    Bytes packet;
    uint32_t at_ms = 0;
};

std::mutex g_mutex;  // all of these; the game is neither read nor sent anything with it held
story::Stages g_stages;
story::Host g_host;
story::Guest g_guest;
std::deque<Injected> g_injected;  // requests of ours the observer has not seen come by yet

// Network thread only.
bool g_started = false;    // the first tick of this sharing is behind us
bool g_far_shown = false;  // "go to them" is on the screen

// Asks our own server like our client does. It passes the observer too, which must not take it for the client's.
void ask(const story::Msg& m) {
    const Bytes payload = story::payload_of(m);
    const uint16_t op = m.what == What::AskEvent    ? kOpUpdateStageChartEventReq
                        : m.what == What::AskBranch ? kOpStageBranchStateReq
                                                    : kOpStageBranchStateDelayEndReq;
    const uint16_t len = static_cast<uint16_t>(payload.size());
    Bytes p(5 + payload.size());
    std::memcpy(p.data(), &op, 2);
    std::memcpy(p.data() + 3, &len, 2);
    std::memcpy(p.data() + 5, payload.data(), payload.size());
    {
        const std::lock_guard lock(g_mutex);
        const uint32_t now = now_ms();
        // The same once more: the one before was lost on its way in.
        std::erase_if(g_injected, [&](const Injected& i) { return i.packet == p || now - i.at_ms >= kSeenAgainMs; });
        g_injected.push_back({p, now});
    }
    if (sniffer_inject_c2s(p)) return;
    const std::lock_guard lock(g_mutex);
    std::erase_if(g_injected, [&](const Injected& i) { return i.packet == p; });
    g_guest.not_sent(m);
}

// Trace quests: log only, on both PCs, with sharing on or off. Each game's journal (in full after a save is loaded,
// then only what changes) and the requests that may move it. Capped, each list apart, so that a chatty one neither
// fills the disk nor takes the others' lines. shortcut: the entry bytes are not understood; name them once two PCs'
// logs are compared.
constexpr size_t kJournalBytes = 512 * 1024;  // of each list, a session
constexpr struct {
    uint16_t op;
    const char* name;
} kJournalAsks[] = {{2535, "SetQuestDialogReq"}, {3118, "QuestDialogEndReq"}, {3042, "MissionTriggerInOutReq"},
                    {2759, "AcquireKnowledgeReq"}};
constexpr uint32_t kJournalAskLines = 100;  // of each. shortcut: silent past it; a missing request then proves nothing

void trace_journal(uint16_t op, std::span<const uint8_t> p) {
    static journal::Seen seen;  // this thread only, as all of these
    static size_t written[std::size(journal::kLists)] = {};
    static uint32_t asked[std::size(kJournalAsks)] = {};
    if (op == kOpLogoutCharacterToFieldServerAck) seen.clear();
    const auto say = [](const std::string& line) {
        static bool told = false;
        if (!std::exchange(told, true)) {
            log::info("Trace quests: which messages move a quest on, and do both games hold the same journal? Entries "
                      "are key:bytes (hex, trailing zeros cut), all of them after a load, then only changes.");
        }
        log::info("Trace quests: {}", line);
    };
    for (size_t i = 0; i < std::size(kJournalAsks); ++i) {
        if (op != kJournalAsks[i].op || asked[i] >= kJournalAskLines) continue;
        ++asked[i];
        std::string hex;
        for (size_t at = 0; at < p.size() && at < 16; ++at) hex += std::format("{:02X}", p[at]);
        say(std::format("our request {} {} ({} B) {}", op, kJournalAsks[i].name, p.size(), hex));
    }
    for (size_t i = 0; i < std::size(journal::kLists); ++i) {
        const journal::List& list = journal::kLists[i];
        if (op != list.op || written[i] >= kJournalBytes) continue;
        const auto lines = seen.changed(list, p);
        if (!lines) {
            static uint32_t odd = 0;
            if (odd++ < 6) say(std::format("{} of {} B is not laid out as expected", list.name, p.size()));
            continue;
        }
        for (const auto& l : *lines) {
            if (written[i] >= kJournalBytes) break;
            written[i] += l.size() + 80;
            say(std::format("{} (part {}){}", list.name, p[0], l));
            if (written[i] >= kJournalBytes) say(std::format("enough {} for this session, no more", list.name));
        }
    }
}

void observe(const uint8_t* packet, size_t size) {
    if (size < 5) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    // This thread only: a save is loaded from the title screen. Fast travel has no logout and does not count.
    static bool loading_save = true;
    static uint32_t loaded_ms = 0;
    if (op == kOpLogoutCharacterToFieldServerAck) loading_save = true;
    trace_journal(op, {packet + 5, size - 5});
    if (op == kOpLoadingCompleteAck && std::exchange(loading_save, false)) loaded_ms = now_ms();
    const auto what = what_is(op);
    if (!what) return;
    const auto m = story::read(*what, {packet + 5, size - 5});
    if (!m) {
        static std::set<uint16_t> told;  // this thread only
        if (told.insert(op).second) {
            log::warn("Quests: a message {} of {} bytes is not one we can read: left out (said once)", op, size - 5);
        }
        return;
    }
    std::optional<story::Msg> end;
    {
        const std::lock_guard lock(g_mutex);
        const auto ours = std::find_if(g_injected.begin(), g_injected.end(), [&](const Injected& i) {
            return i.packet.size() == size && std::memcmp(i.packet.data(), packet, size) == 0;
        });
        if (ours != g_injected.end()) {
            g_injected.erase(ours);
            g_guest.went_in(*m, g_stages, now_ms());
            return;
        }
        const uint32_t now = now_ms();
        const StoryRole role = story_role();
        g_host.on = role == StoryRole::Host;
        g_host.on_own(*m, g_stages, now);
        g_guest.on_own(*m, g_stages, now, loading_save || now - loaded_ms < kFromSaveMs);
        g_stages.apply(*m, now);
        // Not shared (yet): the host's part still keeps the steps, but nobody is told, and no tick comes.
        if (!g_host.on) g_host.tick(g_stages, now), g_host.notes.clear();
        if (role != StoryRole::Guest) g_guest.notes.clear();
        if (role != StoryRole::Guest) end = g_guest.next_end(g_stages, now);  // one that story_reset did not get in
    }
    if (end) ask(*end);
}

// Which stage a boss or named character of our own game comes from (not a copy of the host's).
void note_named(std::span<const uint8_t> load) {
    const auto head = enemy_load::read_head(load);
    if (!head || is_enemy_copy_key(head->key)) return;
    uint32_t stage = 0;
    std::span<const uint8_t> unread;
    if (enemy_load::is_excluded_variant(head->variant)) {
        // The hash of the stage's name, as in story::What::Start. (enemy_load::origin() only knows ambient ones.)
        const auto t0 = enemy_load::t0_offset(load);
        if (t0 && *t0 + 1047 <= load.size()) std::memcpy(&stage, load.data() + *t0 + 1043, 4);
        else unread = load;  // 4090: where the name is in a load is not known (Stages::ai_leads looks for it)
    }
    const std::lock_guard lock(g_mutex);
    g_stages.loaded(head->key, stage, unread);
}

void note_ai_leads(uint32_t actor) {
    std::optional<uint32_t> stage;
    size_t found_at = 0, unread = 0, t0 = 0;
    {
        const std::lock_guard lock(g_mutex);
        const auto u = g_stages.unread.find(actor);
        if (u != g_stages.unread.end()) {
            if (const auto at = enemy_load::origin_at(u->second)) t0 = at->t0;
        }
        stage = g_stages.ai_leads(actor, &found_at);
        if (const auto left = g_stages.unread.find(actor); left != g_stages.unread.end()) unread = left->second.size();
    }
    if (stage) {
        log::info("Quests: stage \"{:08X}\" is led by the boss 0x{:08X}: its steps stay with each game", *stage, actor);
        if (found_at) {
            log::info("Quests: its name is at byte {} of that boss's load (T0 at {})", found_at, t0);
        }
    }
    static std::set<uint32_t> told;  // this thread only
    if (unread && told.size() < 64 && told.insert(actor).second) {
        log::info("Quests: the AI of boss 0x{:08X} is at its next phase, but its load ({} B) does not name one stage "
                  "that runs here: the host's steps of that fight are not kept back", actor, unread);
    }
}

// Why the guest may not ask its server for a quest step right now, or nullptr.
const char* why_not_now(bool in_world) {
    if (!in_world || sniffer_world_loading()) return "we are not in the world yet (loading)";
    if (puppet_local_paused()) return "our game is paused";
    if (boss_cutscene()) return story::kInScene;
    if (boss_fight_here()) return "we are in a boss fight of our own";
    if (hits_own_hp() == 0) return "we are down";
    const auto me = game::actor_world_position(capture_own_player_key());
    const auto told = puppet_remote_position();
    auto copy = puppet_position();
    if (copy) copy->x -= puppet_offset_m();
    const auto away = [&](const std::optional<proto::Vec3>& them) {
        return me && them ? std::optional(enemy_load::flat_distance(*me, *them)) : std::nullopt;
    };
    return story::why_apart(away(told), away(copy));
}

std::string text_of(const story::Step& s) {
    return std::format("step {} (stage {} \"{:08X}\", state {}, {} {})", s.seq, s.key, s.name, s.state,
                       s.kind == story::Kind::Event ? "event" : "branch", s.number);
}

// Network thread. One line per step, and one for many of the same kind (a friend who is far ahead).
void tell(const std::vector<story::Note>& notes) {
    constexpr size_t kLines = 3;
    for (size_t i = 0; i < notes.size(); ++i) {
        const story::Note& n = notes[i];
        const auto same = [&](const story::Note& o) { return o.what == n.what && o.why == n.why; };
        const auto before = static_cast<size_t>(std::count_if(notes.begin(), notes.begin() + i, same));
        if (before > kLines) continue;
        if (before == kLines) {
            log::info("Quests: ...and {} more like that: {}", std::count_if(notes.begin() + i, notes.end(), same),
                      *n.why ? n.why : "done");
            continue;
        }
        const std::string step = text_of(n.step);
        switch (n.what) {
            case NoteWhat::Sent: log::info("Quests: our {} goes to the other player", step); break;
            case NoteWhat::NotSent: log::info("Quests: our {} is not shared: {}", step, n.why); break;
            case NoteWhat::Waits: log::info("Quests: the host's {} waits: {}", step, n.why); break;
            case NoteWhat::Done: log::info("Quests: the host's {} happened here too", step); break;
            case NoteWhat::Refused:
                log::warn("Quests: the host's {} was not taken by our game, and is not tried again: {}", step, n.why);
                break;
            case NoteWhat::Late:
                log::warn("Quests: the host's {} went in just as our own quest moved on: see that it is still right", step);
                break;
            case NoteWhat::Dropped: log::info("Quests: the host's {} is left out: {}", step, n.why); break;
            case NoteWhat::Elsewhere:
                log::info("Quests: the host's {} still does not fit: {}", step, n.why);
                render::hud_notice(render::NoticeSlot::Story,
                                   "your friend is at another point of the story: you help in their fights, "
                                   "your own quests stay as they are",
                                   false, 15000);
                break;
        }
        if (n.what == NoteWhat::Waits && n.why == story::kTooFar) {
            render::hud_notice(render::NoticeSlot::Story, "your friend moved the quest on: go to them", false, 15000);
            g_far_shown = true;
        }
    }
}

}  // namespace

void story_observe_c2s(const uint8_t* packet, size_t size) {
    uint16_t op = 0;
    if (size >= 2) std::memcpy(&op, packet, 2);
    if (op == kOpSetNextBranchTypeFromAIReq && size == 5 + 5 && packet[9] == kAiBossPhase) {
        uint32_t actor;
        std::memcpy(&actor, packet + 5, 4);
        note_ai_leads(actor);
    }
    observe(packet, size);
}

void story_observe_s2c(const uint8_t* packet, size_t size) {
    uint16_t op = 0;
    if (size > 5) std::memcpy(&op, packet, 2);
    if (op == off::kOpActorLoadDataAck) note_named({packet + 5, size - 5});
    observe(packet, size);
}

void story_tick(bool in_world, uint32_t) {
    // The observer's clock may be ahead of our loop's time: every time here is taken with the lock held.
    static uint32_t last_ms = 0;
    const uint32_t passed_ms = now_ms() - last_ms;
    if (passed_ms < kTickMs) return;
    last_ms += passed_ms;
    const bool paused = in_world && puppet_local_paused();
    const bool guest = story_role() == StoryRole::Guest;
    const char* const blocked = guest ? why_not_now(in_world) : nullptr;
    std::vector<story::Msg> asks;
    std::vector<story::Note> notes;
    size_t running = 0, kept = 0;
    // For the next log: which stages run here (key:state, -1: not seen yet), and does either pile grow? At most once
    // a minute, on a change.
    static uint32_t listed_ms = 0;
    static std::string listed;
    std::string listing;
    {
        const std::lock_guard lock(g_mutex);
        const uint32_t now = now_ms();
        if (paused) g_stages.paused(std::min(passed_ms, 1000u), now);
        if (guest) {
            g_guest.tick(g_stages, blocked, now);
            while (const auto m = g_guest.next(g_stages, blocked, now)) asks.push_back(*m);
            notes.swap(g_guest.notes);
        } else {
            g_host.on = true;
            g_host.tick(g_stages, now);
            notes.swap(g_host.notes);
        }
        running = g_stages.all.size(), kept = g_host.book.size();
        if (last_ms - listed_ms >= 60000) {
            listed_ms = last_ms;
            listing = std::format("{} quest stages run in our game | {} steps of ours kept | {} of the host's wait here |",
                                  running, kept, g_guest.queue.size());
            // shortcut: the 32 that started last; more than that have not been seen at once.
            for (size_t i = running - std::min<size_t>(running, 32); i < running; ++i) {
                listing += std::format(" {}:{}", g_stages.all[i].key, static_cast<int32_t>(g_stages.all[i].state));
            }
        }
    }
    for (const auto& m : asks) ask(m);
    if (!g_started) {
        g_started = true;
        log::info("Quests: sharing starts as the {}: {} quest stages run in our game, {} steps of them are done",
                  guest ? "guest" : "host", running, kept);
    }
    if (!listing.empty() && listing != listed) {
        listed = std::move(listing);
        log::info("Quests: {}", listed);
    }
    if (g_far_shown && blocked != story::kTooFar) {
        g_far_shown = false;
        render::hud_notice(render::NoticeSlot::Story, "", false);
    }
    tell(notes);
}

std::optional<std::vector<uint8_t>> story_take_outgoing() {
    if (story_role() != StoryRole::Host) return std::nullopt;
    const std::lock_guard lock(g_mutex);
    return g_host.take();
}

void story_on_message(const std::vector<uint8_t>& bytes, uint32_t) {
    if (story_role() != StoryRole::Guest) return;
    const auto step = story::decode(bytes);
    if (!step) {
        static uint32_t refused = 0;
        if (refused++ % 100 == 0) {
            log::warn("Quests: the host sent {} bytes that are no quest step: ignored ({} so far)", bytes.size(), refused);
        }
        return;
    }
    const std::lock_guard lock(g_mutex);
    g_guest.on_step(*step);
}

void story_reset() {
    std::vector<story::Msg> ends;
    {
        const std::lock_guard lock(g_mutex);
        g_host.stop();
        g_guest.stop();
        while (const auto m = g_guest.next_end(g_stages, now_ms())) ends.push_back(*m);
        g_host.notes.clear();
        g_guest.notes.clear();
    }
    for (const auto& m : ends) ask(m);
    g_started = g_far_shown = false;
}

}  // namespace cdmp::net
