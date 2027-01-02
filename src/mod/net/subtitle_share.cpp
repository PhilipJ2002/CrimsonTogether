#include "mod/net/subtitle_share.h"
#include "mod/net/talk_mouth.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <type_traits>
#include <utility>

#include <safetyhook.hpp>

#include "common/clock.h"
#include "common/move_parent.h"
#include "common/subtitle.h"
#include "common/voice_line.h"
#include "mod/game/actor_lookup.h"
#include "mod/game/hook_head.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/local_capture.h"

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

// --- [coop] share_voice: the voice of those lines (offsets.h: kPlayLineVoice) ---

// Our sound object: no id or pointer of the game's is that high.
constexpr uint64_t kVoiceObject = 0xCD4D'0000'0000'0001;
constexpr int kAkSuccess = 1;
constexpr uint32_t kBankWaitMs = 3000;  // a sound bank not there by then: the talk has moved on

struct ExternalSource {  // Wwise's AkExternalSourceInfo
    uint32_t cookie, codec;
    const wchar_t* file;
    const void* memory;
    uint32_t memory_size, file_id;
};
static_assert(sizeof(ExternalSource) == 32);

using PostEvent = uint32_t(uint32_t, uint64_t, uint32_t, void*, void*, uint32_t, const ExternalSource*, uint32_t);

struct Sound {  // Wwise (AK::SoundEngine), as the game's exe exports it
    bool (*initialized)();
    int (*register_object)(uint64_t);
    int (*listeners)(uint64_t, uint64_t*, uint32_t*);
    int (*listener_at)(uint64_t, void*);
    int (*set_position)(uint64_t, const void*, int);
    int (*set_scaling)(uint64_t, float);
    void (*stop_all)(uint64_t);
    int (*position)(uint64_t, void*);  // may be missing: theirs then plays where we listen
} g_sound{};

// The game's own test and load of an event's sound bank (offsets.h: kEventReady).
struct EventRef {
    uint32_t key, pad;  // the game's hash of the event's name, not Wwise's id
    uintptr_t record;
};
struct PostParams {  // only the switch list is read; we have none
    uintptr_t list;
    uint32_t count, pad;
};
using FindEvent = uintptr_t(EventRef*);
using EventReady = uint8_t(uintptr_t, EventRef*, PostParams*, uintptr_t*, uint8_t);
FindEvent* g_find_event = nullptr;
EventReady* g_event_ready = nullptr;

SafetyHookInline g_post_hook;
SafetyHookInline g_update_hook;
SafetyHookMid g_line_hook;
std::atomic<bool> g_listen{false};
// The ones below: the game's threads and the network thread. Never held over a call into Wwise, which may be
// waiting for a thread of the game's that is itself posting a sound.
std::mutex g_voice_mutex;
voice_line::Names g_spoken;   // by our own game, a short while ago
voice_line::Names g_awaited;  // ours and wanted by them: their sound events are still to be posted
std::string g_playing;        // theirs, the last one taken: cleared when our own game speaks it
voice_line::Line g_waiting;   // that one, until the game's sound update has posted it (name "": none)
uint32_t g_waiting_ms = 0;
std::deque<std::pair<std::vector<uint8_t>, uint32_t>> g_voice_out;
bool g_wanted = false;  // by the other player
uint32_t g_wanted_ms = 0, g_want_sent_ms = 0;

// The game's string at `member`, read to its end (one byte more than a name may have when it is longer).
std::string voice_name(uintptr_t member) {
    const auto head = game::read_ptr(member);
    const auto chars = head ? game::read_ptr(*head) : std::nullopt;
    std::string out;
    for (char c = 0; chars && out.size() <= voice_line::kMaxName && game::safe_read(*chars + out.size(), &c, 1) && c;) {
        out += c;
    }
    return out;
}

// The game's thread, as a dialog line's voice is about to start: rdx the line, r8 the speaker's actor.
void on_line(safetyhook::Context& ctx) {
    const std::string name = voice_name(ctx.rdx + off::kLine_VoiceName);
    if (name.empty()) return;
    // Logged whether it is sent or not: which lines a talk brings here, and with what flags, has not been seen.
    const int shown = game::read<uint8_t>(ctx.rdx + off::kLine_Shown).value_or(0);
    const int voiced = game::read<uint8_t>(ctx.rdx + off::kLine_Voiced).value_or(0);
    const int type = game::read<uint8_t>(ctx.rdx + off::kLine_Type).value_or(0xFF);  // 0xFF: unreadable
    const bool ok = voice_line::name_ok(name);
    const bool send = ok && shown && voiced;
    static std::atomic<int> logged[2];  // apart: lines we leave must not use up the share of those we send
    if (logged[send]++ < kLinesLogged) {
        log::info("Voice: our game speaks [{}] type {}, subtitle {}, voice {}{}", name, type, shown, voiced,
                  send ? "" : ok ? ": left" : ": not a name we send");
    }
    if (!send) return;
    std::optional<proto::Vec3> from;
    if (type != 2 && type != 13 && type != 0xFF) {  // offsets.h: those two do not sound on the speaker
        const auto key = game::read<uint32_t>(ctx.r8 + off::kActor_Key);
        if (key && *key) from = game::actor_world_position(*key);
        if (from && move_parent::is_seat(&from->x)) from.reset();  // a rider reads as its seat, next to the origin
    }
    const uint32_t now = now_ms();
    bool stop = false;
    {
        std::lock_guard lock(g_voice_mutex);
        g_spoken.add(name, now);
        if (g_wanted && now - g_wanted_ms < voice_line::kWantMs) g_awaited.add(name, now, from);
        stop = name == g_playing;
        if (stop) g_playing.clear();
    }
    if (stop) g_sound.stop_all(kVoiceObject);  // our own game speaks it now
}

// A sound event with external sources: one whose voice file we wait for is told to the other player.
void note_post(uint32_t event, const ExternalSource* sources, uint32_t count) {
    std::lock_guard lock(g_voice_mutex);
    for (uint32_t i = 0; i < count && !g_awaited.names.empty(); ++i) {
        ExternalSource s{};
        if (!game::safe_read(reinterpret_cast<uintptr_t>(sources + i), &s, sizeof s) || !s.file) continue;
        std::wstring file;
        for (wchar_t c = 0; file.size() <= voice_line::kMaxName + 4 &&
                            game::safe_read(reinterpret_cast<uintptr_t>(s.file + file.size()), &c, sizeof c) && c;) {
            file += c;
        }
        const std::string name = voice_line::stem(file);
        const uint32_t now = now_ms();
        std::optional<proto::Vec3> from;
        if (name.empty() || !g_awaited.has(name, now, kStaleMs, true, &from)) continue;
        static int logged = 0;  // under the lock
        const bool as_expected = s.cookie == event;
        if (logged < kLinesLogged) {
            ++logged;
            log::info("Voice: [{}] posted as event {:08X}, cookie {:08X}, codec {}{}{}", name, event, s.cookie, s.codec,
                      from ? std::format(", spoken at ({:.1f}, {:.1f}, {:.1f})", from->x, from->y, from->z)
                           : std::string(", speaker's spot unknown"),
                      as_expected ? "" : ": not the shape we know, not sent");
        }
        if (!as_expected || !event) continue;
        g_voice_out.emplace_back(voice_line::encode({event, name, from}), now);
        if (g_voice_out.size() > kMaxQueued) g_voice_out.pop_front();
    }
}

uint32_t on_post(uint32_t event, uint64_t object, uint32_t flags, void* callback, void* cookie, uint32_t count,
                 const ExternalSource* sources, uint32_t playing) {
    if (count && sources) note_post(event, sources, std::min(count, 4u));
    return g_post_hook.unsafe_call<uint32_t>(event, object, flags, callback, cookie, count, sources, playing);
}

// Moves `where`, the listener's AkWorldTransform as read, to the speaker's spot (voice_line::spot); our own
// character's sound object tells where the engine has us. False, `where` untouched: something does not add up.
bool to_speaker(const proto::Vec3& from, uint8_t* where) {
    const uint32_t own = capture_own_player_key();
    const auto us = own ? game::actor_world_position(own) : std::nullopt;
    auto object = own ? game::find_actor(own) : std::nullopt;
    for (const uint32_t offset : {off::kActor_ComponentTable, off::kComponents_Sound, off::kSoundComponent_Data,
                                  off::kSoundData_Emitter}) {
        if (object) object = game::read_ptr(*object + offset);
    }
    const auto id = object ? game::read<uint32_t>(*object + off::kSoundEmitter_Id) : std::nullopt;
    alignas(16) uint8_t ours[64]{};
    const bool found = us && id && *id && g_sound.position && g_sound.position(*id, ours) == kAkSuccess;
    std::array<double, 3> mine{}, listener{};
    std::memcpy(mine.data(), ours + off::kWorldTransform_Position, sizeof mine);
    std::memcpy(listener.data(), where + off::kWorldTransform_Position, sizeof listener);
    const auto spot = found ? voice_line::spot(from, *us, mine, listener) : std::nullopt;
    // The first test in the game reads from this whether the engine's coordinates are the world's.
    static int logged = 0;  // the sound update only
    if (logged < kLinesLogged) {
        ++logged;
        const proto::Vec3 we = us.value_or(proto::Vec3{});
        log::info("Voice: speaker at ({:.1f}, {:.1f}, {:.1f}), we at ({:.1f}, {:.1f}, {:.1f}); in the sound engine we "
                  "are at ({:.1f}, {:.1f}, {:.1f}), the listener at ({:.1f}, {:.1f}, {:.1f}){}",
                  from.x, from.y, from.z, we.x, we.y, we.z, mine[0], mine[1], mine[2], listener[0], listener[1],
                  listener[2], !found ? ": no sound object of ours to measure from" : spot ? "" : ": does not add up");
    }
    if (spot) std::memcpy(where + off::kWorldTransform_Position, spot->data(), sizeof *spot);
    return spot.has_value();
}

// Wwise's own thread: their line's sound is over (the cookie is the mouth's number).
struct SoundEnded {  // the head of Wwise's AkCallbackInfo
    void* cookie;
};
void on_sound_end(int, SoundEnded* info) { mouth_sound_ended(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(info->cookie))); }
constexpr uint32_t kAkEndOfEvent = 1;

// Their line, on a sound object of ours where the speaker stands, else where our game's listener is: one post, nothing
// of the dialogue.
void play(const voice_line::Line& line, uint32_t waited_ms) {
    const auto manager = game::read_ptr(off::kImageBase + off::kSoundManagerPtr);
    const auto codec = manager ? game::read<uint8_t>(*manager + off::kSoundManager_Codec) : std::nullopt;
    if (!g_sound.initialized() || !codec || !*codec) {
        log::info("Voice: [{}] not played: the sound engine is not there", line.name);
        return;
    }
    const std::wstring file = std::wstring(line.name.begin(), line.name.end()) + L".wem";
    const ExternalSource source{line.event, *codec, file.c_str(), nullptr, 0, 0};
    g_sound.register_object(kVoiceObject);  // again each time: a load may have dropped it
    uint64_t listeners[4]{};
    uint32_t count = 4;
    const uint64_t listener =
        g_sound.listeners(kVoiceObject, listeners, &count) == kAkSuccess && count ? listeners[0] : 1;  // 1: the game's
    // shortcut: set down as the line starts and not moved after; follow the speaker (or us) if a walk shows.
    alignas(16) uint8_t where[64]{};  // AkWorldTransform (48 bytes)
    const bool heard = g_sound.listener_at(listener, where) == kAkSuccess;
    alignas(16) uint8_t theirs[64];
    std::memcpy(theirs, where, sizeof theirs);
    const bool at_speaker = heard && line.from && to_speaker(*line.from, theirs) &&
                            g_sound.set_position(kVoiceObject, theirs, 3 /* emitter and listener */) == kAkSuccess;
    const bool placed = at_speaker || (heard && g_sound.set_position(kVoiceObject, where, 3) == kAkSuccess);
    // At the speaker: it carries as far as the game's own. Where we listen: a few metres of camera make no difference.
    g_sound.set_scaling(kVoiceObject, at_speaker ? 1.0f : 100.0f);
    // shortcut: one line at a time, so a bystander's line would cut a talk's; filter by type (+0x55) or let them
    // overlap once the log shows which types there are.
    g_sound.stop_all(kVoiceObject);
    const uint32_t mouth = line.from ? mouth_ask(*line.from) : 0;  // 0: no mouth to move
    const uint32_t id = g_post_hook.unsafe_call<uint32_t>(
        line.event, kVoiceObject, mouth ? kAkEndOfEvent : 0u,
        mouth ? reinterpret_cast<void*>(&on_sound_end) : nullptr, reinterpret_cast<void*>(uintptr_t{mouth}), 1u,
        &source, 0u);
    if (mouth && !id) mouth_sound_ended(mouth);
    bool gone = false;
    {
        std::lock_guard lock(g_voice_mutex);
        gone = g_playing != line.name;  // our own game spoke it, or a newer one came, while this was set up
    }
    if (gone) g_sound.stop_all(kVoiceObject);
    static int logged = 0;  // the sound update only
    if (logged < kLinesLogged) {
        ++logged;
        log::info("Voice: theirs [{}] event {:08X}: playing id {}{}, sound bank ready after {} ms{}", line.name,
                  line.event, id, id ? "" : " (not started)", waited_ms,
                  at_speaker ? ", from the speaker's spot" : placed ? ", where we listen" : " (no listener position)");
    }
}

// The game's key (kFindEvent) of their event, which came as Wwise's id. 0 unless our own game speaks lines with it
// (offsets.h: kVoiceEventsPtr): theirs is posted only then.
// shortcut: a line with an event of its own name is not in that table and is not played; add those our own game posts
// if the log shows such lines.
uint32_t voice_event_key(uint32_t event) {
    const auto settings = game::read_ptr(off::kImageBase + off::kVoiceEventsPtr);
    const auto member = settings ? game::read_ptr(*settings + off::kVoiceEvents_Table) : std::nullopt;
    const auto table = member ? game::read_ptr(*member) : std::nullopt;
    if (!table) return 0;
    const auto field = [](uint32_t key, uint32_t offset) {
        EventRef ref{key, 0, 0};
        const uintptr_t record = g_find_event(&ref);
        return record ? game::read<uint32_t>(record + offset).value_or(0) : 0u;
    };
    return voice_line::voice_key(
        event, off::kVoiceEvents,
        [&](size_t i) { return game::read<uint32_t>(*table + i * sizeof(EventRef)).value_or(0); },
        [&](uint32_t key) { return field(key, off::kEventRecord_Id); },
        [&](uint32_t key) { return field(key, off::kEventRecord_Instead); });
}

// 1: the event can be posted. 0: the game is loading its sound bank, ask again. -1: not to be had. -2: not a voice
// event of ours. From the game's sound update only, where the game itself asks this with load = 1. Its bank is then
// loaded as for its own sounds.
int event_ready(uintptr_t manager, uint32_t event) {
    static bool faulted = false;
    if (faulted || game::read_ptr(off::kImageBase + off::kSoundManagerPtr) != manager) return -1;
    const auto settings = game::read_ptr(manager + off::kSoundManager_Settings);
    const auto by_name =
        settings ? game::read<uint8_t>(*settings + off::kSoundSettings_BankByName) : std::nullopt;
    if (!by_name || !game::read_ptr(off::kImageBase + off::kSoundEventsPtr)) return -1;
    __try {
        static uint32_t allowed = 0, key = 0;  // the last one found, not looked for again each frame
        if (event != allowed) {
            const uint32_t found = voice_event_key(event);
            if (!found) return -2;
            allowed = event;
            key = found;
        }
        EventRef ref{key, 0, 0};
        ref.record = g_find_event(&ref);
        if (!ref.record) return -1;  // this game does not know the event
        const auto bank = game::read_ptr(ref.record + off::kEventRecord_Bank);
        if (!bank || !game::read_ptr(ref.record + off::kEventRecord_Lock) || !game::read_ptr(*bank + off::kBank_Lock)) {
            return -1;
        }
        const auto name = *by_name ? game::read_ptr(*bank) : std::nullopt;  // loaded by name: *[bank] is it
        if (*by_name && !(name && game::read_ptr(*name))) return -1;
        PostParams params{};
        uintptr_t object = 0;  // none: nothing that depends on one is looked at
        if (g_event_ready(manager, &ref, &params, &object, 1)) return 1;
        const auto state = game::read<uint8_t>(*bank + off::kBank_State);
        return !state || (*state & off::kBankState_Failed) ? -1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        faulted = true;
        log::error("Voice: loading a sound bank faulted; no more of their voice lines this session");
        return -1;
    }
}

// Their line waiting for its sound bank: the sound update only.
void play_waiting(uintptr_t manager) {
    voice_line::Line line;
    uint32_t since = 0;
    {
        std::lock_guard lock(g_voice_mutex);
        if (g_waiting.name != g_playing) g_waiting = {};  // our own game spoke it meanwhile
        line = g_waiting;
        since = g_waiting_ms;
    }
    if (line.name.empty()) return;
    const int ready = event_ready(manager, line.event);
    const uint32_t waited = now_ms() - since;
    if (!ready && waited < kBankWaitMs) return;
    {
        std::lock_guard lock(g_voice_mutex);
        if (g_waiting.name != line.name || g_waiting.event != line.event) return;  // a newer one: the next frame
        g_waiting = {};
    }
    if (ready > 0) return play(line, waited);
    static int logged = 0;  // the sound update only
    if (logged < kLinesLogged) {
        ++logged;
        log::info("Voice: theirs [{}] event {:08X} not played: {} ({} ms)", line.name, line.event,
                  ready == -2  ? "not one of our game's voice events"
                  : ready != 0 ? "its sound bank cannot be had here"
                               : "its sound bank did not load in time",
                  waited);
    }
}

// The game's sound update, once a frame: where it loads its own queued sounds' banks and posts them.
uint8_t on_sound_update(uintptr_t manager, float seconds) {
    const uint8_t result = g_update_hook.unsafe_call<uint8_t>(manager, seconds);
    static std::atomic<bool> told{false};
    if (!told.exchange(true)) log::info("Voice: the game's sound update is running through us");
    play_waiting(manager);
    return result;
}

bool voice_hook() {
    const HMODULE exe = GetModuleHandleW(nullptr);
    const uintptr_t base = reinterpret_cast<uintptr_t>(exe);
    const struct {
        uintptr_t rva;
        const uint8_t* head;
        size_t size;
    } functions[] = {{off::kPlayLineVoice, off::kPlayLineVoiceHead, sizeof off::kPlayLineVoiceHead},
                     {off::kSoundUpdate, off::kSoundUpdateHead, sizeof off::kSoundUpdateHead},
                     {off::kEventReady, off::kEventReadyHead, sizeof off::kEventReadyHead},
                     {off::kFindEvent, off::kFindEventHead, sizeof off::kFindEventHead}};
    bool other_mod = false;
    for (const auto& f : functions) {
        bool other = false;
        const std::string why = base == off::kImageBase ? game::head_usable(base + f.rva, f.head, f.size, &other)
                                                        : std::string("other image base");
        if (!why.empty()) {
            log::warn("Voice: the game's function at 0x{:X} is not recognised ({}); no voice lines", f.rva, why);
            return false;
        }
        other_mod |= other;
    }
    g_find_event = reinterpret_cast<FindEvent*>(base + off::kFindEvent);
    g_event_ready = reinterpret_cast<EventReady*>(base + off::kEventReady);
    const auto find = [exe](auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(exe, name));
        return fn != nullptr;
    };
    PostEvent* post = nullptr;
    if (!find(post,
              "?PostEvent@SoundEngine@AK@@YAII_KIP6AXW4AkCallbackType@@PEAUAkCallbackInfo@@@ZPEAXIPEAU"
              "AkExternalSourceInfo@@I@Z") ||
        !find(g_sound.initialized, "?IsInitialized@SoundEngine@AK@@YA_NXZ") ||
        !find(g_sound.register_object, "?RegisterGameObj@SoundEngine@AK@@YA?AW4AKRESULT@@_K@Z") ||
        !find(g_sound.listeners, "?GetListeners@Query@SoundEngine@AK@@YA?AW4AKRESULT@@_KPEA_KAEAI@Z") ||
        !find(g_sound.listener_at,
              "?GetListenerPosition@Query@SoundEngine@AK@@YA?AW4AKRESULT@@_KAEAVAkWorldTransform@@@Z") ||
        !find(g_sound.set_position,
              "?SetPosition@SoundEngine@AK@@YA?AW4AKRESULT@@_KAEBVAkWorldTransform@@W4AkSetPositionFlags@@@Z") ||
        !find(g_sound.set_scaling, "?SetScalingFactor@SoundEngine@AK@@YA?AW4AKRESULT@@_KM@Z") ||
        !find(g_sound.stop_all, "?StopAll@SoundEngine@AK@@YAX_K@Z")) {
        log::warn("Voice: the game does not offer the sound functions we know; no voice lines");
        return false;
    }
    if (!find(g_sound.position, "?GetPosition@Query@SoundEngine@AK@@YA?AW4AKRESULT@@_KAEAVAkWorldTransform@@@Z")) {
        log::warn("Voice: the game does not tell where a sound object is; theirs plays where we listen");
    }
    // Off until the hook is in place: other threads post sounds all the time.
    g_post_hook = safetyhook::create_inline(reinterpret_cast<void*>(post), reinterpret_cast<void*>(on_post),
                                            SafetyHookInline::StartDisabled);
    if (!g_post_hook || !g_post_hook.enable()) {
        log::warn("Voice: the sound hook could not be installed; no voice lines");
        return false;
    }
    g_update_hook = safetyhook::create_inline(reinterpret_cast<void*>(base + off::kSoundUpdate),
                                              reinterpret_cast<void*>(on_sound_update),
                                              SafetyHookInline::StartDisabled);
    if (!g_update_hook || !g_update_hook.enable()) {
        log::warn("Voice: the sound update hook could not be installed; no voice lines");
        return false;
    }
    g_line_hook = safetyhook::create_mid(reinterpret_cast<void*>(base + off::kPlayLineVoice), on_line);
    if (g_sound.initialized()) g_sound.register_object(kVoiceObject);
    log::info("Voice: hooks {}{}", g_line_hook ? "installed" : "FAILED to install",
              other_mod ? " (on top of another mod's)" : "");
    return static_cast<bool>(g_line_hook);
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

void voice_listen() { g_listen = voice_hook(); }

std::optional<std::vector<uint8_t>> voice_take_outgoing(uint32_t now_ms) {
    std::lock_guard lock(g_voice_mutex);
    if (g_listen && (!g_want_sent_ms || now_ms - g_want_sent_ms >= voice_line::kWantEveryMs)) {
        g_want_sent_ms = now_ms;
        return voice_line::encode_want();
    }
    while (!g_voice_out.empty()) {
        auto [bytes, at] = std::move(g_voice_out.front());
        g_voice_out.pop_front();
        if (now_ms - at < kStaleMs) return std::move(bytes);
    }
    return std::nullopt;
}

void voice_on_message(const std::vector<uint8_t>& bytes, uint32_t now_ms, const std::string& not_here) {
    if (voice_line::is_want(bytes)) {
        if (!g_listen) return;  // our own switch is off: this game is not hooked and tells nothing
        std::lock_guard lock(g_voice_mutex);
        if (!std::exchange(g_wanted, true)) log::info("Voice: the other player wants to hear our conversation lines");
        g_wanted_ms = now_ms;
        return;
    }
    const auto line = voice_line::decode(bytes);
    std::string why = !line ? "not a voice line" : !g_listen ? "off here" : not_here;
    if (why.empty()) {
        std::lock_guard lock(g_voice_mutex);
        // shortcut: theirs that reaches us before our own game speaks it is stopped then, a short echo.
        if (g_spoken.has(line->name, now_ms, subtitle::kOwnMs)) {
            why = "our game spoke the same";
        } else if (g_waiting_ms && now_ms - g_waiting_ms < voice_line::kMinGapMs) {
            why = "too soon after the one before";
        } else {
            g_playing = line->name;
            g_waiting = *line;  // posted by the game's sound update once its bank is there; the newest wins
            g_waiting_ms = now_ms;
            return;
        }
    }
    static int logged = 0;  // the network thread only
    if (logged < kLinesLogged) {
        ++logged;
        log::info("Voice: theirs not played ({}){}{}", why, line ? ": " : "", line ? line->name : std::string());
    }
}

}  // namespace cdmp::net
