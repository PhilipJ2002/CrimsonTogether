#include "mod/net/talk_mouth.h"

#include <windows.h>

#include <atomic>
#include <format>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>

#include <safetyhook.hpp>

#include "common/clock.h"
#include "common/voice_line.h"
#include "mod/game/actor_lookup.h"
#include "mod/game/hook_head.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/local_capture.h"
#include "mod/net/native_suppress.h"

namespace cdmp::net {
namespace {
namespace off = game::build_4090;

constexpr uint8_t kLayer = 6;  // the face layer the game's own lines talk on
constexpr int kLogged = 100;
constexpr uint32_t kNone = ~0u;  // no handle

using Hold = void(uintptr_t directory, void* out, uint32_t key);
using Release = void(void* held);
using Describe = void(void* request);
using Play = uint32_t(uintptr_t face, void* request, uint8_t keep);
using Current = uint32_t(uintptr_t face, uint8_t layer);
using Weight = void(uintptr_t owner, uint8_t layer, float weight);
using Stop = void(uintptr_t owner, uint8_t layer, float fade, uint8_t curve);

struct Game {
    Hold* hold;
    Release* release_actor;
    Describe* describe;
    Play* play;
    Current* current;
    Weight* weight;
    Stop* stop;
    Release* release_ref;
    Release* release_name;
} g_game{};

SafetyHookMid g_hook;
std::mutex g_mutex;  // g_asked
voice_line::Mouth g_asked;
std::atomic<uint32_t> g_ended{0};
std::atomic<bool> g_on{false};
// The line update only.
voice_line::Mouth g_open;
uint32_t g_open_handle = 0, g_tried = 0;

struct Face {
    uintptr_t face, owner, clip;  // the face component, the owner of its layers, the talking clip
};

// The actor's face with a layer to talk on and its talking clip, every hop read before the game's code follows it
// (kFacePlay does not check them all itself).
std::optional<Face> face_of(uintptr_t actor) {
    const auto hop = [](std::optional<uintptr_t> at, uint32_t offset) {
        auto next = at ? game::read_ptr(*at + offset) : std::nullopt;
        if (next && !*next) next.reset();
        return next;
    };
    const auto components = hop(hop(actor, off::kActor_ComponentTable), off::kComponents_CharacterControl);
    const auto face = hop(components, 0x130);
    const auto data = hop(hop(hop(face, 0), 0x8), 0x50);
    const auto object = hop(data, 0x8);
    if (!object || game::read<uint8_t>(*object + 0x15) != uint8_t{0}) return std::nullopt;
    const auto owner = hop(*object - 0x28, 0x210);
    const auto layers = hop(owner, 0x210);
    const auto array = hop(layers, 0x8);
    if (!array || !hop(owner, 0x1D8)) return std::nullopt;
    const uint32_t count = game::read<uint32_t>(*layers + 0x10).value_or(0);
    bool layer = false;
    for (uint32_t i = 0; i < count && i < 64 && !layer; ++i) layer = game::read<uint8_t>(*array + i * 0xA8) == kLayer;
    const auto record = hop(hop(components, 0xB8), 0x30);
    const auto clip = hop(record, 0x68);
    if (!layer || !clip || record == game::read_ptr(off::kImageBase + off::kNoCharacterRecordPtr) ||
        clip == game::read_ptr(off::kImageBase + off::kNoFaceClipPtr) ||
        game::read<uint8_t>(*clip + 0x15) != uint8_t{0}) {
        return std::nullopt;
    }
    return Face{*face, *owner, *clip};
}

// What the game's line code does to start the talking clip (0x63F8F0), field for field.
uint32_t talk(const Face& f) {
    alignas(16) uint8_t request[0xC0]{};
    const uintptr_t empty = off::kImageBase + off::kEmptyName;
    std::memcpy(request + 0x8, &empty, sizeof empty);
    g_game.describe(request);
    // One more holder of the clip, as the game counts them.
    if (*reinterpret_cast<const uint8_t*>(f.clip + 0x14)) {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(f.clip + 0x10));
    } else {
        ++*reinterpret_cast<uint32_t*>(f.clip + 0x10);
    }
    *reinterpret_cast<uint8_t*>(f.clip + 0x16) = 1;
    std::memcpy(request + 0x18, &f.clip, sizeof f.clip);
    const auto fade = game::read<float>(off::kImageBase + off::kFaceFadePtr).value_or(0.0f);
    const auto curve = game::read<uint8_t>(off::kImageBase + off::kFaceCurvePtr).value_or(0);
    request[0x0] = kLayer;
    request[0x44] = 1;
    request[0x53] = 6;
    std::memcpy(request + 0x58, &fade, sizeof fade);
    request[0x5C] = curve;
    request[0x6E] = 0;
    // 0, where the game passes 1 for this clip: with 1 a clip the layer remembers is not started again (0x331C3F1).
    const uint32_t handle = g_game.play(f.face, request, 0);
    g_game.release_ref(request + 0x88);
    g_game.release_ref(request + 0x78);
    g_game.release_ref(request + 0x18);
    g_game.release_name(request + 0x8);
    return handle;
}

// And to end it (0x6447D0): only while the layer still plays what we started.
void hush(const Face& f, uint32_t handle) {
    if (g_game.current(f.face, kLayer) != handle) return;
    const auto fade = game::read<float>(off::kImageBase + off::kFaceFadePtr).value_or(0.0f);
    const auto curve = game::read<uint8_t>(off::kImageBase + off::kFaceCurvePtr).value_or(0);
    g_game.weight(f.owner, kLayer, 1.0f);
    g_game.stop(f.owner, kLayer, fade, curve);
}

// Opens (handle kNone) or closes the mouth of `key`, the actor held as the game holds a speaker meanwhile. The new
// handle, kNone when nothing was started.
uint32_t on_face(uintptr_t manager, uint32_t key, uint32_t handle) {
    __try {
        const auto directory = game::read_ptr(manager + off::kLineManager_Actors);
        if (!directory || !*directory) return kNone;
        alignas(16) uint8_t held[0x40]{};
        g_game.hold(*directory, held, key);
        uint32_t result = kNone;
        uintptr_t actor = 0;
        std::memcpy(&actor, held + off::kHeld_Actor, sizeof actor);
        if (held[off::kHeld_Ok] && actor && game::read<uint32_t>(actor + off::kActor_Key) == key) {
            if (const auto face = face_of(actor)) {
                if (handle == kNone) result = talk(*face);
                else hush(*face, handle);
            }
        }
        const uintptr_t vtable = off::kImageBase + off::kVtActorHeld;
        std::memcpy(held, &vtable, sizeof vtable);
        g_game.release_actor(held);
        return result;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_on = false;
        log::error("Mouth: moving a mouth faulted; no more this session");
        return kNone;
    }
}

// The game's thread, once a frame, at the head of the line update: rcx the line manager.
void on_line_update(safetyhook::Context& ctx) {
    if (!g_on) return;
    voice_line::Mouth asked;
    {
        std::lock_guard lock(g_mutex);
        asked = g_asked;
    }
    const auto step = voice_line::mouth_step(asked, g_open, g_tried, g_ended.load(), now_ms());
    static int logged = 0;  // this thread only
    if (step.close) {
        on_face(ctx.rcx, g_open.key, g_open_handle);
        if (logged < kLogged) log::info("Mouth: actor 0x{:08X} stops", g_open.key);
        g_open = {};
    }
    if (!step.open) return;
    g_tried = asked.seq;
    const uint32_t handle = on_face(ctx.rcx, asked.key, kNone);
    if (logged < kLogged) {
        ++logged;
        log::info("Mouth: actor 0x{:08X} {} (handle {})", asked.key,
                  handle == kNone ? "could not be made to talk" : "talks", static_cast<int32_t>(handle));
    }
    if (handle != kNone) {
        g_open = asked;
        g_open_handle = handle;
    }
}

// Not our own character, not a villager of ours held hidden behind the host's copy, and with a face that can talk.
bool can_talk(uint32_t key, uintptr_t actor) {
    return key != capture_own_player_key() && !suppress_is_hidden(key) && face_of(actor).has_value();
}

}  // namespace

void mouth_install() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const struct {
        uintptr_t rva;
        const uint8_t* head;
        size_t size;
    } functions[] = {{off::kLineUpdate, off::kLineUpdateHead, sizeof off::kLineUpdateHead},
                     {off::kFaceDesc, off::kFaceDescHead, sizeof off::kFaceDescHead},
                     {off::kFacePlay, off::kFacePlayHead, sizeof off::kFacePlayHead},
                     {off::kFaceCurrent, off::kFaceCurrentHead, sizeof off::kFaceCurrentHead},
                     {off::kFaceWeight, off::kFaceWeightHead, sizeof off::kFaceWeightHead},
                     {off::kFaceStop, off::kFaceStopHead, sizeof off::kFaceStopHead},
                     {off::kRefRelease, off::kRefReleaseHead, sizeof off::kRefReleaseHead},
                     {off::kNameRelease, off::kNameReleaseHead, sizeof off::kNameReleaseHead},
                     {off::kActorHold, off::kActorHoldHead, sizeof off::kActorHoldHead},
                     {off::kActorRelease, off::kActorReleaseHead, sizeof off::kActorReleaseHead}};
    for (const auto& f : functions) {
        bool other = false;
        const std::string why = base == off::kImageBase ? game::head_usable(base + f.rva, f.head, f.size, &other)
                                                        : std::string("other image base");
        if (!why.empty()) {
            log::warn("Mouth: the game's function at 0x{:X} is not recognised ({}); no mouth moves", f.rva, why);
            return;
        }
    }
    const auto set = [base](auto& fn, uintptr_t rva) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(base + rva);
    };
    set(g_game.hold, off::kActorHold);
    set(g_game.release_actor, off::kActorRelease);
    set(g_game.describe, off::kFaceDesc);
    set(g_game.play, off::kFacePlay);
    set(g_game.current, off::kFaceCurrent);
    set(g_game.weight, off::kFaceWeight);
    set(g_game.stop, off::kFaceStop);
    set(g_game.release_ref, off::kRefRelease);
    set(g_game.release_name, off::kNameRelease);
    g_hook = safetyhook::create_mid(reinterpret_cast<void*>(base + off::kLineUpdate), on_line_update);
    g_on = static_cast<bool>(g_hook);
    log::info("Mouth: hook {}", g_hook ? "installed" : "FAILED to install");
}

uint32_t mouth_ask(const proto::Vec3& spot) {
    if (!g_on) return 0;
    // shortcut: looks at every actor, once for each of their lines; search only tracked keys if the sound hitches.
    const auto key = game::actor_nearest(spot, voice_line::kMouthReach, can_talk);
    static int logged = 0;  // the sound update only
    if (logged < kLogged) {
        ++logged;
        log::info("Mouth: {} at ({:.1f}, {:.1f}, {:.1f}){}",
                  key ? "their speaker stands" : "nobody with a face that can talk stands", spot.x, spot.y, spot.z,
                  key ? std::format(": actor 0x{:08X}", *key) : std::string());
    }
    if (!key) return 0;
    std::lock_guard lock(g_mutex);
    g_asked = {g_asked.seq + 1, *key, now_ms()};
    return g_asked.seq;
}

void mouth_sound_ended(uint32_t line) {
    uint32_t ended = g_ended.load();
    while (ended < line && !g_ended.compare_exchange_weak(ended, line)) {}
}

}  // namespace cdmp::net
