#include "mod/net/menu_pause.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <format>
#include <optional>
#include <vector>

#include <safetyhook.hpp>

#include "mod/game/hook_head.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/local_capture.h"
#include "mod/net/remote_puppet.h"

namespace cdmp::net {
namespace {
namespace off = game::build_4090;

SafetyHookInline g_hook;
std::atomic<bool> g_active{false};
std::atomic<uint32_t> g_kept{0};
std::atomic<uint64_t> g_menu_ms{0};  // the last frame with a menu that slows the world
bool g_keep_world = false;  // set before the hook is

// ---------------------------------------------------------------- our own death scene
using game::has_vtable;
using game::read;
using game::read_ptr;
using revive::Rescue;
using revive::Screen;

uintptr_t g_base = 0;
bool g_can_request = false, g_can_close = false;  // the two functions are the ones we know
std::atomic<Rescue::Act> g_ask{Rescue::Act::None};

struct Seen {
    revive::Scene scene;
    uint64_t at_ms = 0;
    uint8_t root = 0xEE, shown = 0xEE;  // the UI phase
    // The death screen: 0xEE = not found. state 0 and 1 = shown.
    uint8_t state = 0xEE, input = 0xEE, choices = 0xEE, chosen = 0xEE, partial = 0, force = 0;
};
SRWLOCK g_seen_lock = SRWLOCK_INIT;
Seen g_seen;
std::atomic<bool> g_screen_known{false};  // found once: from then on its absence means something

std::optional<uintptr_t> own_actor() {
    const auto world = read_ptr(g_base + off::kWorldSystemSlot);
    const auto manager = world ? read_ptr(*world + off::kWorldSystem_ActorManager) : std::nullopt;
    const auto actor = manager ? read_ptr(*manager + off::kActorManager_ControlledActor) : std::nullopt;
    if (!actor || !has_vtable(*actor, g_base + off::kVtControlledActor)) return std::nullopt;
    return actor;
}

std::optional<uintptr_t> own_status() {
    const auto actor = own_actor();
    const auto components = actor ? read_ptr(*actor + off::kActor_ComponentTable) : std::nullopt;
    const auto status = components ? read_ptr(*components + off::kComponents_Status) : std::nullopt;
    if (!status || !has_vtable(*status, g_base + off::kVtStatusComponent)) return std::nullopt;
    return status;
}

std::optional<uintptr_t> phase_manager() {
    const auto root = read_ptr(g_base + off::kUiPhaseRoot);
    return root ? read_ptr(*root + off::kUiPhaseRoot_Manager) : std::nullopt;
}

// The death screen among the open views. That [document+0x118] is the view's control is likely, not proven (the
// time scale function calls its slot 47 there, and the death screen's slot 47 returns the 1.0 it expects); if it
// is wrong the screen is never found, `screen` stays Unknown and nothing is done on its account.
void find_screen(uintptr_t views, Seen& s) {
    const auto list = read_ptr(views + off::kViews_List);
    const auto first = list ? read_ptr(*list) : std::nullopt;
    const uint32_t n = list ? read<uint32_t>(*list + 8).value_or(0) : 0;
    for (uint32_t i = 0; first && i < n && i < 1024; ++i) {
        const auto view = read_ptr(*first + i * 8ull);
        const auto holder = view ? read_ptr(*view + off::kView_Holder) : std::nullopt;
        const auto document = holder ? read_ptr(*holder + off::kViewHolder_Document) : std::nullopt;
        const auto control = document ? read_ptr(*document + off::kDocument_Control) : std::nullopt;
        if (!control || !has_vtable(*control, g_base + off::kVtDeathScreen)) continue;
        const auto at = [&](uint32_t field) { return read<uint8_t>(*control + field).value_or(0xEE); };
        s.state = read<uint8_t>(*document + off::kDocument_State).value_or(0xEE);
        s.input = at(off::kDeathScreen_TakesInput);
        s.choices = at(off::kDeathScreen_Choices);
        s.chosen = at(off::kDeathScreen_Chosen);
        s.partial = at(off::kDeathScreen_Partial) == 1;
        s.force = at(off::kDeathScreen_Force) == 1;
        g_screen_known = true;
        return;
    }
}

Seen look(void* views) {
    Seen s;
    s.at_ms = GetTickCount64();
    const auto status = own_status();
    const auto phases = phase_manager();
    if (!status || !phases) return s;
    const auto dead = read<uint8_t>(*status + off::kStatus_Dead), fatal = read<uint8_t>(*status + off::kStatus_Fatal);
    const auto pending = read<uint8_t>(*status + off::kStatus_RevivePending);
    const auto over = read<uint8_t>(*phases + off::kUiPhase_On + off::kUiPhaseGameOver);
    if (!dead || !fatal || !pending || !over) return s;
    s.scene.valid = true;
    s.scene.dead = *dead != 0;
    s.scene.over = *over == 1;
    s.scene.pending = *pending < revive::kNoType ? *pending : revive::kNoType;
    s.root = read<uint8_t>(*phases + off::kUiPhase_Root).value_or(0xEE);
    s.shown = read<uint8_t>(*phases + off::kUiPhase_Shown).value_or(0xEE);
    if (!s.scene.dead && !s.scene.over) return s;
    find_screen(reinterpret_cast<uintptr_t>(views), s);
    const bool found = s.state != 0xEE;
    if (found && s.chosen < revive::kNoType) s.scene.screen = Screen::Pressed;
    else if (!s.scene.over) s.scene.screen = Screen::None;
    else if (!found || s.state > 1) s.scene.screen = g_screen_known ? Screen::None : Screen::Unknown;
    else s.scene.screen = s.choices == 1 && s.input == 1 ? Screen::Offered : Screen::Opening;
    return s;
}

using ReviveRequest = uint32_t*(__fastcall*)(void*, uint32_t*, uint8_t, uint8_t, uint8_t, uint8_t);
using PhaseRequest = void(__fastcall*)(void*, uint8_t, uint8_t);

// SEH wrappers (no C++ objects).
bool guarded_request(ReviveRequest fn, uint32_t* error, uint8_t type, uint8_t partial, uint8_t force) {
    __try {
        fn(nullptr, error, type, partial, 0, force);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool guarded_phase_off(PhaseRequest fn, void* phases) {
    __try {
        fn(phases, off::kUiPhaseGameOver, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// In the frame, with what was read in this very frame.
void act_in_frame(Rescue::Act act, const Seen& s) {
    if (act == Rescue::Act::Respawn && g_can_request && s.scene.valid && s.scene.dead &&
        s.scene.pending == revive::kNoType) {
        // A choice that got stuck is asked for as the player made it, else the revive point.
        const bool pressed = s.scene.screen == Screen::Pressed;
        const uint8_t type = pressed ? s.chosen : off::kReviveTypeRevivePoint;
        uint32_t error = 0;
        g_can_request = guarded_request(reinterpret_cast<ReviveRequest>(g_base + off::kReviveRequest), &error, type,
                                        pressed ? s.partial : 0, pressed ? s.force : 0);
        const auto status = own_status();
        log::info("Death: asked the game for its revive type {}: {}, error 0x{:X}, now open: type {}", type,
                  g_can_request ? "called" : "EXCEPTION, not tried again", error,
                  status ? read<uint8_t>(*status + off::kStatus_RevivePending).value_or(0xEE) : 0xEE);
    } else if (act == Rescue::Act::CloseScreen && g_can_close && s.scene.valid && !s.scene.dead && s.scene.over &&
               s.root == 4) {
        const auto phases = phase_manager();
        if (!phases) return;
        g_can_close = guarded_phase_off(reinterpret_cast<PhaseRequest>(g_base + off::kUiPhaseRequest),
                                        reinterpret_cast<void*>(*phases));
        log::info("Death: the game's death scene switched off ({})",
                  g_can_close ? "called" : "EXCEPTION, not tried again");
    } else {
        log::info("Death: nothing done in the frame (it no longer applies, or the game's function is not ours to call)");
    }
}

void on_frame(void* views) {
    static uint64_t next_ms = 0;  // the game's UI thread only
    const Rescue::Act ask = g_ask.exchange(Rescue::Act::None);
    const uint64_t now = GetTickCount64();
    if (now < next_ms && ask == Rescue::Act::None) return;
    next_ms = now + 100;
    const Seen s = look(views);
    if (ask != Rescue::Act::None) act_in_frame(ask, s);
    AcquireSRWLockExclusive(&g_seen_lock);
    g_seen = s;
    ReleaseSRWLockExclusive(&g_seen_lock);
}

Seen seen() {
    AcquireSRWLockShared(&g_seen_lock);
    const Seen s = g_seen;
    ReleaseSRWLockShared(&g_seen_lock);
    return s;
}

// The id of the stage "Dead" that still runs in our client, checked against the slot it runs in: the message below
// ends whatever stage it names.
std::optional<uint64_t> dead_stage() {
    static std::optional<uint32_t> dead_slot;  // the same one all session: the place in the game's stage table
    const auto actor = own_actor();
    if (!actor) return std::nullopt;
    for (const auto owner : {actor, read_ptr(*actor + off::kActor_Child)}) {
        const auto components = owner ? read_ptr(*owner + off::kActor_ComponentTable) : std::nullopt;
        const auto component = components ? read_ptr(*components + off::kComponents_Stage) : std::nullopt;
        const auto manager = component ? read_ptr(*component + off::kStageComponent_Manager) : std::nullopt;
        if (!manager || !has_vtable(*manager, g_base + off::kVtStageManager)) continue;
        const uint64_t id = read<uint64_t>(*manager + off::kStages_DeadId).value_or(0);
        const auto slots = read_ptr(*manager + off::kStages_Slots);
        const uint32_t n = read<uint32_t>(*manager + off::kStages_SlotCount).value_or(0);
        if (!slots || !n || n > 65536) return std::nullopt;
        std::vector<uint8_t> bytes(size_t{n} * off::kStageSlot_Size);
        if (!game::safe_read(*slots, bytes.data(), bytes.size())) return std::nullopt;
        const auto id_in = [&](uint32_t slot) {
            uint64_t v = 0;
            std::memcpy(&v, bytes.data() + size_t{slot} * off::kStageSlot_Size, 8);
            return v;
        };
        for (uint32_t i = 0; (id & off::kStageIdRunning) && i < n; ++i) {
            if (id_in(i) != id) continue;
            dead_slot = i;
            return id;
        }
        // A death that found the slot taken leaves an id that never ran; the slot still has the old one.
        if (dead_slot && *dead_slot < n && (id_in(*dead_slot) & off::kStageIdRunning)) return id_in(*dead_slot);
        return std::nullopt;
    }
    log::info("Death: the game's stage manager was not found");
    return std::nullopt;
}

float __fastcall ui_time_scale(void* self) {
    const float v = g_hook.call<float>(self);
    on_frame(self);
    if (v < 1.0f) g_menu_ms.store(GetTickCount64(), std::memory_order_relaxed);
    if (g_keep_world && g_active.load(std::memory_order_relaxed) && v < 1.0f) {
        if (g_kept.fetch_add(1, std::memory_order_relaxed) == 0) {
            log::info("Menu pause: a menu tried to slow the world (scale {:.2f}); kept at 1 for co-op", v);
        }
        return 1.0f;
    }
    return v;
}

}  // namespace

bool menu_pause_install(bool keep_world) {
    if (g_hook) return true;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    bool other_mod = false;
    const std::string why =
        base == off::kImageBase
            ? game::head_usable(base + off::kUiTimeScale, off::kUiTimeScaleHead, sizeof off::kUiTimeScaleHead, &other_mod)
            : std::string("other image base");
    if (!why.empty()) {
        log::warn("Menu pause: UI time scale function not recognised ({}); menus still pause the world", why);
        return false;
    }
    g_base = base;
    g_keep_world = keep_world;
    bool other = false;  // another mod's hook on them is fine: we only call them
    g_can_request = game::head_usable(base + off::kReviveRequest, off::kReviveRequestHead, sizeof off::kReviveRequestHead, &other).empty();
    g_can_close = game::head_usable(base + off::kUiPhaseRequest, off::kUiPhaseRequestHead, sizeof off::kUiPhaseRequestHead, &other).empty();
    if (!g_can_request || !g_can_close) log::warn("Death: a function of the game's death screen was not recognised");
    g_hook = safetyhook::create_inline(reinterpret_cast<void*>(base + off::kUiTimeScale),
                                       reinterpret_cast<void*>(ui_time_scale));
    log::info("Menu pause: hook {}{}", g_hook ? "installed" : "FAILED to install",
              other_mod ? " (on top of another mod's)" : "");
    return static_cast<bool>(g_hook);
}

void menu_pause_set_active(bool on) {
    if (g_active.exchange(on) != on && g_hook && g_keep_world) {
        log::info("Menu pause: menus {} the world now", on ? "no longer pause" : "pause");
    }
}

bool menu_pause_installed() { return static_cast<bool>(g_hook); }
bool menu_open() {
    const uint64_t at = g_menu_ms.load(std::memory_order_relaxed);
    return at && GetTickCount64() - at < 250;
}

revive::Scene death_scene() {
    const Seen s = seen();
    return s.at_ms && GetTickCount64() - s.at_ms < 1000 ? s.scene : revive::Scene{};
}

void death_scene_ask(Rescue::Act act) { g_ask = act; }

bool death_scene_end() {
    const uint32_t user = capture_own_user_key();
    const auto id = g_base && user ? dead_stage() : std::nullopt;
    if (!id) return false;
    std::vector<uint8_t> p(17, 0);  // the last byte: reason 0 = a normal end
    const uint32_t no_info = 0xFFFFFFFF;  // with it an id the client does not know changes nothing
    std::memcpy(p.data(), &user, 4);
    std::memcpy(p.data() + 4, &*id, 8);
    std::memcpy(p.data() + 12, &no_info, 4);
    puppet_inject_s2c(off::kOpDeleteSequencerAck, p);
    return true;
}

std::string death_scene_diag() {
    const Seen s = seen();
    static constexpr const char* kScreens[] = {"unknown", "none", "opening", "offered", "pressed"};
    return std::format("read {} | dead {} death scene {} screen {} open revive {} | UI root {} phase {} | screen state {} "
                       "input {} choices {} chosen {} (0xEE = not found)",
                       s.scene.valid, s.scene.dead, s.scene.over, kScreens[static_cast<int>(s.scene.screen)],
                       s.scene.pending, s.root, s.shown, s.state, s.input, s.choices, s.chosen);
}

}  // namespace cdmp::net
