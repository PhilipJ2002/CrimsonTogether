#include "mod/net/item_gift.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>

#include <safetyhook.hpp>

#include "common/item_offer.h"
#include "mod/game/actor_lookup.h"
#include "mod/game/hook_head.h"
#include "mod/game/inventory_read.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/local_capture.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/troc_sniffer.h"
#include "mod/render/hud.h"

namespace cdmp::net {
namespace {
namespace off = game::build_4090;
using namespace item_offer;

constexpr uint16_t kOpDiscardItemReq = 2775;             // u16 bag | u16 slot | i64 count | where to
constexpr uint16_t kOpDiscardItemAck = 2827;             // u32 own actor
constexpr uint16_t kOpDiscardItemNak = 2240;             // u32 own actor | u32 error
constexpr uint16_t kOpRemoveItemToInventoryAck = 2968;
constexpr uint16_t kOpAddItemToInventoryAck = 2374;      // item values from +12
constexpr uint16_t kOpUpdateItemDataAck = 3087;          // item values from +6
constexpr uint16_t kOpMercenaryInventoryItemListAck = 2301;  // item values from +13
constexpr uint16_t kOpLogoutReservedActorLogoutReq = 2491;   // 5 x u32 actor (0 = none): our own objects go
constexpr uint16_t kOpCreateItemFromTrItemValueCheatReq = 2359;  // one item value
constexpr uint16_t kOpTrNak = 1013;  // no length: u16 1013 | u8 | u32 error | u16 the refused request | u64

constexpr float kNearM = 10.0f;
constexpr const char* kKeyName = "Ctrl+Backspace";  // coop.cpp has Ctrl+0..9, - and =

// The game's table of item kinds, build 4090 (RVAs). Both functions are compared
// with their own bytes first; the second's hold the distance to kTexts.
constexpr uintptr_t kItemTable = 0x70AB170;    // -> +0x18 slots of 0x30 B {u32 key, .., +0x20 ItemInfo*}, +0x20 u32 how many
constexpr uintptr_t kItemTableGet = 0x3F1130;  // ItemInfo*(table, u32 index): loads it if need be, null = not from this thread
constexpr uint8_t kItemTableGetHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x18,
                                         0x48, 0x89, 0x74, 0x24, 0x20, 0x57, 0x48, 0x83, 0xEC, 0x30,
                                         0x8B, 0xEA, 0x48, 0x8B, 0xF1, 0x3B, 0x51, 0x20};
constexpr uintptr_t kTextGet = 0x1597410;   // const char*(text object), its second virtual: text at kTexts +0x58 + [object+0x18]
constexpr uint8_t kTextGetHead[] = {0x8B, 0x41, 0x18, 0x48, 0x8B, 0x0D, 0x0E, 0xA5, 0xA2, 0x05, 0x3B, 0x41, 0x60, 0x72, 0x08};
constexpr uintptr_t kTexts = 0x6FC1928;     // -> +0x58 all texts, +0x60 u32 their size
constexpr uintptr_t kBags = 0x70AA948;      // -> the table of bags, read as the server's own stacking code does (0x277C3FF)
constexpr size_t kInfoSize = 0x24A;         // as much of an ItemInfo as we read

// Guards everything below; held for moments only, never while the game or the overlay is called.
std::mutex g_mutex;
using Lock = std::lock_guard<std::mutex>;
ThrowWatch g_watch;
Giver g_giver([] {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<uint32_t>(t.QuadPart) ^ (GetCurrentProcessId() << 16);
}());
Taker g_taker;
uint8_t g_slot = 0;  // which of our characters the game's own requests name

// ---- Trace gifts: log only. What would it take to hand over gear whole, and when does the game save?
std::unordered_map<uint64_t, Bytes> g_values;  // item number -> its whole value as the game last sent it
std::deque<Bytes> g_thrown_values;             // of what we threw away, until it comes back
uint64_t g_changed_at = 0;                     // GetTickCount64 of our last item change; 0: none
std::filesystem::file_time_type g_changed_file_time;

// Once a session, before the first line.
void trace_header() {
    static std::once_flag told;
    std::call_once(told, [] {
        log::info("Trace gifts: what does a thrown item's whole value hold, is it the same when picked up again, and "
                  "how soon after an item change does the game write its save? (+offset=bytes, against a plain item)");
    });
}

// Caller holds g_mutex.
void trace_changed() {
    g_changed_at = GetTickCount64();
    g_changed_file_time = std::filesystem::file_time_type::clock::now();
}

// Caller holds g_mutex. Keeps the values a message brings; for one of ours that brings a thrown kind back, the line.
std::string trace_values(Span p, size_t head, bool added) {
    std::string back;
    if (p.size() <= head || (p.size() - head) % kItemSize) return back;
    for (size_t at = head; at < p.size(); at += kItemSize) {
        const Span v = p.subspan(at, kItemSize);
        const uint64_t no = get<uint64_t>(v, 0);
        const auto t = added ? std::find_if(g_thrown_values.begin(), g_thrown_values.end(),
                                            [&](const Bytes& b) { return get<uint32_t>(b, 8) == get<uint32_t>(v, 8); })
                             : g_thrown_values.end();
        if (t != g_thrown_values.end()) {
            back = std::format("Trace gifts: kind {} came to our bag, {} number; against what we threw away:{}",
                               get<uint32_t>(v, 8), get<uint64_t>(*t, 0) == no ? "the same" : "a new",
                               differences(*t, v));
            g_thrown_values.erase(t);
        }
        if (g_values.size() >= 8192) g_values.clear();
        g_values[no] = Bytes(v.begin(), v.end());
    }
    return back;
}

// shortcut: silent past 200 lines here and 150 save writes below; a missing line then proves nothing.
void trace_line(const std::string& line) {
    static std::atomic<int> lines{0};  // the sniffer's thread and the network's
    if (line.empty() || lines++ >= 200) return;
    trace_header();
    log::info("{}", line);
}

// Network thread: a throw of ours, offered or not.
void trace_thrown(const ThrowWatch::Thrown& t) {
    if (!t.key) return;
    Bytes value;
    {
        Lock lock(g_mutex);
        if (const auto v = g_values.find(t.no); v != g_values.end()) {
            value = v->second;
            g_thrown_values.push_back(value);
            if (g_thrown_values.size() > 8) g_thrown_values.pop_front();
        }
    }
    std::string differs = " (its whole value was never seen)";
    if (!value.empty()) {
        Bytes plain = plain_item(get<uint32_t>(value, 8), get<int64_t>(value, 0xE));
        put(plain, 0, get<uint64_t>(value, 0));
        differs = differences(plain, value);
    }
    trace_line(std::format("Trace gifts: threw away {} x kind {}, {}; its value:{}", t.count, t.key, fate(t), differs));
}

// Network thread, no lock held: the save files' times only, nothing is opened for writing or read.
void trace_save_writes() {
    static uint64_t looked_at = 0;
    static std::map<std::filesystem::path, std::filesystem::file_time_type> seen;
    static int lines = 0;
    const uint64_t now = GetTickCount64();
    std::filesystem::file_time_type changed;
    {
        Lock lock(g_mutex);
        if (!g_changed_at || now - g_changed_at > 10 * 60 * 1000 || now - looked_at < 2000 || lines >= 150) return;
        changed = g_changed_file_time;
    }
    looked_at = now;
    wchar_t local[MAX_PATH * 2] = {};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH * 2);
    if (n == 0 || n >= MAX_PATH * 2) return;
    std::error_code ec;
    const auto root = std::filesystem::path(local) / L"Pearl Abyss" / L"CD" / L"save";
    for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != L".save") continue;
        std::error_code se;
        const auto at = std::filesystem::last_write_time(it->path(), se);
        if (se || lines >= 150) continue;
        // Every write after the first look: one right before another item change counts too.
        const auto [last, first] = seen.try_emplace(it->path(), at);
        if (first ? at <= changed : last->second == at) continue;
        last->second = at;
        ++lines;
        trace_header();
        // Without the first folder, which is named after the player's account.
        const auto inside = it->path().lexically_relative(root);
        std::filesystem::path shown;
        for (auto part = std::next(inside.begin()); part != inside.end(); ++part) shown /= *part;
        const auto name = (shown.empty() ? inside : shown).generic_u8string();
        log::info("Trace gifts: save file {} written {:+.1f} s from our last item change",
                  std::string(name.begin(), name.end()),
                  std::chrono::duration<double>(at - changed).count());
    }
}

// The sniffer thread has no clock of the link's: one of our own for both.
uint32_t clock_ms() { return static_cast<uint32_t>(GetTickCount64()); }

// A peer can cause these lines: enough for any evening, not a full disk.
bool may_log() {
    static int lines = 0;  // network thread
    return ++lines <= 500;
}

// ------------------------------------------------------------- the item table
struct ItemView {
    std::optional<Facts> facts;  // nullopt: this game cannot tell
    std::string name;
    std::string traits;  // Trace gifts: more of the kind's fields, as they are
};

// No C++ objects here: SEH and destructors don't mix.
uintptr_t guarded_get(uintptr_t table, uint32_t index, bool& failed) {
    __try {
        return reinterpret_cast<uintptr_t(__fastcall*)(uintptr_t, uint32_t)>(off::kImageBase + kItemTableGet)(table, index);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        failed = true;
        return 0;
    }
}

std::atomic<bool> g_table_failed{false};  // the game's getter faulted once: never called again

std::string item_name(uintptr_t info_name) {
    const auto object = game::read_ptr(info_name);
    const auto vtable = object ? game::read_ptr(*object) : std::nullopt;
    const auto get_text = vtable ? game::read_ptr(*vtable + 8) : std::nullopt;
    const auto texts = game::read_ptr(off::kImageBase + kTexts);
    if (!get_text || *get_text != off::kImageBase + kTextGet || !texts) return {};
    const auto at = game::read<uint32_t>(*object + 0x18), size = game::read<uint32_t>(*texts + 0x60);
    const auto all = game::read_ptr(*texts + 0x58);
    if (!at || !size || !all || *at >= *size) return {};
    uint8_t raw[64] = {};
    if (!game::safe_read(*all + *at, raw, std::min<size_t>(sizeof raw, *size - *at))) return {};
    return clean_name(raw);
}

// The number of the ordinary bag.
std::optional<uint16_t> ordinary_bag() {
    auto p = game::read_ptr(off::kImageBase + kBags);
    for (const uintptr_t at : {0x0, 0x8, 0x220}) {
        if (p) p = game::read_ptr(*p + at);
    }
    return p ? game::read<uint16_t>(*p + 0x82) : std::nullopt;
}

// What a kind's ItemInfo (its first kInfoSize bytes) says; `bag` = the ordinary bag's number.
Facts facts_of(const Bytes& b, uint16_t bag) {
    Facts f;
    f.max_stack = get<int64_t>(b, 0x10);
    f.capped = b[0x32] != 0;
    f.own_bag = get<uint16_t>(b, 0x248) != bag;
    f.blocked = b[0x08] != 0 || b[0x27] != 0;  // or a pre-order bonus
    f.discardable = b[0x1C] != 0;
    f.equipment = get<uint16_t>(b, 0x4A) != 0xFFFF;
    f.money = get<uint64_t>(b, 0x218) != 0;
    f.use_immediately = b[0x31] != 0;
    f.max_endurance = get<uint16_t>(b, 0x0A);
    // As the create core reads them (0x2FA65E2, 0x2FA692D); no list, none.
    f.enchant_levels = game::read<uint16_t>(get<uint64_t>(b, 0x190) + 8).value_or(0);
    f.max_sockets = game::read<uint32_t>(get<uint64_t>(b, 0x188) + 0x20).value_or(0);
    return f;
}

// Network thread, no lock held.
ItemView look_up(uint32_t key) {
    static const bool usable = [] {
        bool hooked = false;
        std::string why = game::head_usable(off::kImageBase + kItemTableGet, kItemTableGetHead, sizeof kItemTableGetHead, &hooked);
        if (why.empty()) why = game::head_usable(off::kImageBase + kTextGet, kTextGetHead, sizeof kTextGetHead, &hooked);
        if (!why.empty()) log::warn("Items: another build of the game ({}): no items are given or taken", why);
        return why.empty();
    }();
    ItemView v{std::nullopt, std::format("item #{}", key), {}};
    if (!usable || g_table_failed) return v;
    const auto table = game::read_ptr(off::kImageBase + kItemTable);
    const auto slots = table ? game::read_ptr(*table + 0x18) : std::nullopt;
    const auto n = table ? game::read<uint32_t>(*table + 0x20) : std::nullopt;
    if (!slots || !n || *n == 0 || *n > 0xFFFF) return v;
    Bytes all(size_t{*n} * 0x30), b(kInfoSize);
    if (!game::safe_read(*slots, all.data(), all.size())) return v;
    uint32_t i = 0;
    while (i < *n && get<uint32_t>(all, size_t{i} * 0x30) != key) ++i;
    if (i == *n) return v;
    bool failed = false;
    uintptr_t info = guarded_get(*table, i, failed);
    if (failed) {
        g_table_failed = true;
        log::warn("Items: the game's item table failed: no more items are given or taken");
    }
    if (!info) info = get<uint64_t>(all, size_t{i} * 0x30 + 0x20);
    if (!game::safe_read(info, b.data(), b.size()) || get<uint32_t>(b, 0) != key || get<uint32_t>(b, 4) != i) return v;
    const auto bag = ordinary_bag();
    if (!bag || *bag == 0xFFFF) return v;
    const Facts f = facts_of(b, *bag);
    v.facts = f;
    // Offsets of 1.0.0.4090 as read in the exe, never checked live: levels and sockets sit behind two pointers.
    const auto behind = [&](size_t at, uint32_t off_) {
        const auto x = game::read<uint32_t>(get<uint64_t>(b, at) + off_);
        return x ? std::format("0x{:X}", *x) : std::string("?");
    };
    v.traits = std::format("type 0x{:X} equipType 0x{:X} gimmick 0x{:X} discardable {} singly {} usedAtOnce {} stack {} "
                           "levels {} sockets {}",
                           get<uint16_t>(b, 0x38), get<uint16_t>(b, 0x4A), get<uint16_t>(b, 0x52), b[0x1C], b[0x1D],
                           b[0x31], f.max_stack, behind(0x190, 8), behind(0x188, 0x20));
    if (std::string name = item_name(info + 0x90); !name.empty()) v.name = std::move(name);
    return v;
}

std::string label(const std::string& name, uint32_t count) { return count == 1 ? name : std::format("{} x {}", count, name); }

// ------------------------------------------------------------------- the glue
void notice(std::string text, bool warn, unsigned ms = 6000) {
    render::hud_notice(render::NoticeSlot::Item, std::move(text), warn, ms, true);
}

// About what we threw. It covers the line about what our friend offers us: that one comes back after it.
void notice_ours(std::string text, bool warn) {
    notice(std::move(text), warn);
    Lock lock(g_mutex);
    g_taker.covered(clock_ms());
}

bool inject(uint16_t op, uint8_t slot, const Bytes& payload) {
    Bytes p(5);
    put(p, 0, op);
    p[2] = slot;
    put(p, 3, static_cast<uint16_t>(payload.size()));
    p.insert(p.end(), payload.begin(), payload.end());
    return sniffer_inject_c2s(std::move(p));
}

bool friend_is_near() {
    const uint32_t own = capture_own_player_key();
    const auto a = own ? game::actor_world_position(own) : std::nullopt;
    auto b = puppet_remote_position();  // not their copy, which stays behind while they ride
    if (!b && (b = puppet_position())) b->x -= puppet_offset_m();
    return a && b && std::hypot(a->x - b->x, a->y - b->y, a->z - b->z) <= kNearM;
}

// Edges only, and only while the game is in front (GetAsyncKeyState sees every window's keys).
bool key_pressed() {
    static bool was_down = false;
    const bool down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_BACK) & 0x8000);
    const bool pressed = down && !was_down;
    was_down = down;
    if (!pressed) return false;
    DWORD pid = 0;
    if (const HWND front = GetForegroundWindow()) GetWindowThreadProcessId(front, &pid);
    return pid == GetCurrentProcessId();
}

void on_thrown(const ThrowWatch::Thrown& t, uint32_t now) {
    trace_thrown(t);
    if (!friend_is_near()) {
        log::info("Items: threw away {} x item {}; the other player is not within {:.0f} m: not offered", t.count, t.key, kNearM);
        return;
    }
    const ItemView item = t.key ? look_up(t.key) : ItemView{std::nullopt, "This item", {}};
    if (!item.traits.empty()) trace_line(std::format("Trace gifts: kind {} \"{}\": {}", t.key, item.name, item.traits));
    const char* why = t.problem ? t.problem : why_not(item.facts, t.enchant, t.count);
    if (!why) {
        Lock lock(g_mutex);
        if (t.object && !g_giver.ground_works()) why = "this game does not take it off the ground";
        else if (!g_giver.offer(t.key, static_cast<uint32_t>(t.count), t.object, now)) why = "too many at once";
    }
    if (why) {
        log::info("Items: threw away {} x item {} (\"{}\"), not offered: {}", t.count, t.key, item.name, why);
        notice_ours(std::format("{} can't be given: {}", item.name, why), true);
        return;
    }
    log::info("Items: offered {} x item {} (\"{}\", at most {} in a stack), {}", t.count, t.key, item.name, item.facts->max_stack,
              t.object ? std::format("on the ground as 0x{:08X}", t.object) : "destroyed by the throw");
    notice_ours(std::format("Your friend can take {} for {} s", label(item.name, static_cast<uint32_t>(t.count)), kOfferMs / 1000), false);
}

void on_give(const Giver::Event& e, uint8_t slot) {
    using W = Giver::What;
    if (e.what == W::Remove) {
        Bytes b(20);
        put(b, 0, e.object);
        const bool ok = inject(kOpLogoutReservedActorLogoutReq, slot, b);
        log::info("Items: the other player wants {} x item {}; asking our server to take 0x{:08X} off the ground{}", e.count, e.key,
                  e.object, ok ? "" : " (NOT sent)");
        return;
    }
    if (e.what == W::Taken) {
        log::info("Items: gave {} x item {}: nothing of it is left here", e.count, e.key);
        notice_ours(std::format("Your friend took {}", label(look_up(e.key).name, e.count)), false);
    } else if (e.what == W::Stuck) {
        log::warn("Items: our server left 0x{:08X} on the ground: {} x item {} not given, and nothing that falls to the "
                  "ground is offered again until the game is restarted", e.object, e.count, e.key);
        notice_ours(std::format("{} stays here: your friend could not take it", label(look_up(e.key).name, e.count)), true);
    } else {
        log::info("Items: our offer of {} x item {} is over: {}", e.count, e.key,
                  e.what == W::Withdrawn ? std::format("it is no longer on the ground (reason 0x{:02X})", e.reason)
                                         : "not taken in time");
    }
}

void on_take(const Taker::Event& e, uint8_t slot) {
    using W = Taker::What;
    const std::string what = label(look_up(e.key).name, e.count);
    switch (e.what) {
        case W::Show:
            if (may_log()) log::info("Items: the other player offers {} x item {} (\"{}\")", e.count, e.key, what);
            notice(std::format("Your friend dropped {} for you: {} to take it", what, kKeyName), false, e.detail);
            break;
        case W::Create: {
            const bool ok = inject(kOpCreateItemFromTrItemValueCheatReq, slot, plain_item(e.key, e.count));
            log::info("Items: {} x item {} is ours to take; asking our server for it{}", e.count, e.key, ok ? "" : " (NOT sent)");
            break;
        }
        case W::Got:
            log::info("Items: took {} x item {}", e.count, e.key);
            notice(std::format("You took {}", what), false);
            break;
        // Refused, NotSent: the item exists nowhere else now, so the line stays until the one that says it is taken or lost.
        case W::Refused:
            log::info("Items: our server refused {} x item {} (error 0x{:08X}); the key tries again", e.count, e.key, e.detail);
            notice(e.detail ? std::format("No room for {}? Make some, then {} again", what, kKeyName)
                            : std::format("You carry all you can of {}: use some, then {} again", what, kKeyName), true, kOfferMs);
            break;
        case W::NotSent:
            log::info("Items: the request for {} x item {} did not go out (a menu?); the key tries again", e.count, e.key);
            notice(std::format("{} is still waiting: back in the game, {} again", what, kKeyName), true, kOfferMs);
            break;
        case W::NoAnswer:
            log::warn("Items: whether our server made {} x item {} is not known: not asked again{}", e.count, e.key,
                      e.detail ? ", and no more offers are looked at until the game is restarted" : "");
            notice(std::format("The game did not say whether you got {}: look in your bag", what), true, 15000);
            break;
        case W::Gone:
            if (e.detail || may_log()) log::info("Items: the offer of {} x item {} was withdrawn", e.count, e.key);
            if (e.detail) notice(std::format("{} is no longer there", what), true);
            break;
        case W::Expired:
            if (e.detail || may_log()) {
                log::info("Items: the offer of {} x item {} ran out{}", e.count, e.key, e.detail ? " after it was given: it is lost" : "");
            }
            if (e.detail) notice(std::format("{} is lost: there was no room for it in time", what), true);
            break;
    }
}

// ---------------------------------------------------- [coop] gift_log
// Giving gear is not built: it needs to see these in a real session first. What
// the game's own discard and remove are given, and the item's value as the
// game's own converter and writer make it just before. Reads only: nothing is
// changed, sent or removed. Build 4090 (RVAs), each compared with its own bytes.
// (inventory, u32* error, actor, u16 bag, u16 slot, i64 count, place)
constexpr uintptr_t kDiscardCore = 0x2FD2600;
constexpr uint8_t kDiscardCoreHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x4C, 0x89, 0x44, 0x24, 0x18,
                                        0x48, 0x89, 0x54, 0x24, 0x10, 0x55, 0x56, 0x57, 0x41, 0x54,
                                        0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D};
// (inventory, u32* error, -, u8* flag, {entry*, u32 n}*); an entry is 0x20 bytes:
// +0 i64 count, +8 u16 slot, +0x10 i64 item number, +0x18 u16 bag
constexpr uintptr_t kRemoveCore = 0x2FD5E40;
constexpr uint8_t kRemoveCoreHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x4C, 0x89, 0x4C, 0x24, 0x20,
                                       0x4C, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x54, 0x24, 0x10,
                                       0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41};
constexpr uintptr_t kItemToValue = 0x27C53C0;  // (value, item*, u16 slot); the value is 0x1B8 bytes
constexpr uint8_t kItemToValueHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
                                        0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20,
                                        0x33, 0xED, 0x48, 0xC7, 0x01, 0xFF, 0xFF, 0xFF};
// (writer*, value*): calls nothing of the writer but its second virtual, write(this, from, u32 size)
constexpr uintptr_t kValueWrite = 0x27C55E0;
constexpr uint8_t kValueWriteHead[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18,
                                       0x55, 0x57, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8B,
                                       0xEC, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x02};
constexpr uintptr_t kBagKinds = 0x70AB150;  // -> the game's table from a bag's key to its number in an inventory

SafetyHookMid g_discard_hook, g_remove_hook;
struct Snapshot {
    uint64_t number;
    Bytes value;
};
std::vector<Snapshot> g_snapshots;  // under g_mutex: what was about to leave a bag
// shortcut: this many of each per game session, far more than a play test throws away
std::atomic<int> g_discards_left{100}, g_removes_left{100};

// What the game's writer writes into: our own, with only its write() doing anything.
struct Sink {
    const void* const* vtable;
    size_t n;
    uint8_t bytes[kItemSize];
};
bool sink_write(Sink* s, const void* from, uint32_t size) {
    if (s->n + size <= sizeof s->bytes) std::memcpy(s->bytes + s->n, from, size);
    s->n += size;
    return true;
}
uint64_t sink_other() { return 0; }
const void* const kSinkVtable[] = {reinterpret_cast<const void*>(&sink_other), reinterpret_cast<const void*>(&sink_write),
                                   reinterpret_cast<const void*>(&sink_other), reinterpret_cast<const void*>(&sink_other),
                                   reinterpret_cast<const void*>(&sink_other), reinterpret_cast<const void*>(&sink_other)};

// The item's value as the game would send it. The converter fills a fixed value: its lists must fit the room it
// has (5 sockets counted at +0x70, 12 dyes at +0x80, 3 entries at +0xB0). No C++ objects: SEH.
bool item_value(uintptr_t item, uint16_t slot, Sink& sink) {
    __try {
        if (*reinterpret_cast<const uint16_t*>(item + 8) == 0xFFFF || *reinterpret_cast<const uint8_t*>(item + 0x70) > 5 ||
            *reinterpret_cast<const uint32_t*>(item + 0x80) > 12 || *reinterpret_cast<const uint32_t*>(item + 0xB0) > 3) {
            return false;
        }
        alignas(16) uint8_t value[0x200] = {};
        reinterpret_cast<void*(__fastcall*)(void*, uintptr_t, uint16_t)>(off::kImageBase + kItemToValue)(value, item, slot);
        reinterpret_cast<void(__fastcall*)(Sink*, void*)>(off::kImageBase + kValueWrite)(&sink, value);
        return sink.n == kItemSize;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string hex(Span b) {
    std::string s;
    for (const uint8_t c : b) s += std::format("{:02X}", c);
    return s;
}

// The table's word on the item's kind (the item holds its place in the table, not its key).
void log_kind(uintptr_t item) {
    const auto table = game::read_ptr(off::kImageBase + kItemTable);
    const auto index = game::read<uint16_t>(item + 8);
    if (!table || !index || g_table_failed) return;
    const auto slots = game::read_ptr(*table + 0x18);
    if (!slots || *index >= game::read<uint32_t>(*table + 0x20).value_or(0)) return;
    bool failed = false;
    uintptr_t info = guarded_get(*table, *index, failed);
    if (failed) g_table_failed = true;
    if (!info) info = game::read_ptr(*slots + uintptr_t{*index} * 0x30 + 0x20).value_or(0);
    Bytes b(kInfoSize);
    const auto bag = ordinary_bag();
    if (!game::safe_read(info, b.data(), b.size()) || get<uint32_t>(b, 4) != *index || !bag) return;
    const Facts f = facts_of(b, *bag);
    log::info("Gift log:   kind {} (\"{}\"): equipment {} (type 0x{:04X}), gimmick 0x{:04X}, item type {}, discardable {}, "
              "blocked {}, money {}, own bag {}, use at once {}, max stack {}, max wear {}, refinement levels {}, "
              "max sockets {}",
              get<uint32_t>(b, 0), item_name(info + 0x90), f.equipment, get<uint16_t>(b, 0x4A), get<uint16_t>(b, 0x52),
              b[0x38], f.discardable, f.blocked, f.money, f.own_bag, f.use_immediately, f.max_stack, f.max_endurance,
              f.enchant_levels, f.max_sockets);
}

// Game's server thread. `number`: what the request names, 0 when it names none.
void log_leaving(const char* what, uintptr_t inventory, uint16_t bag, uint16_t slot, int64_t count, uint64_t number) {
    const auto kinds = game::read_ptr(off::kImageBase + kBagKinds);
    const auto in = kinds ? game::bag_number(*kinds, bag) : std::nullopt;
    const auto item = in ? game::item_at(inventory, *in, slot) : std::nullopt;
    const auto no = item ? game::read<uint64_t>(*item) : std::nullopt;
    log::info("Gift log: {}: bag {} slot {} count {} (names item {}), found item {}", what, bag, slot, count, number,
              no ? std::format("{}", *no) : "none");
    if (!no) return;
    log_kind(*item);
    Sink sink{kSinkVtable, 0, {}};
    if (!item_value(*item, slot, sink)) {
        log::warn("Gift log:   its value could not be read ({} bytes written)", sink.n);
        return;
    }
    const Span value(sink.bytes, kItemSize);
    log::info("Gift log:   value of {}: {}", *no, hex(value));
    Lock lock(g_mutex);
    std::erase_if(g_snapshots, [&](const Snapshot& s) { return s.number == *no; });
    if (g_snapshots.size() >= 32) g_snapshots.erase(g_snapshots.begin());
    g_snapshots.push_back({*no, Bytes(value.begin(), value.end())});
}

// At the entry of the discard core: its 5th and 6th arguments are on the stack. No exception goes into the game.
void on_discard_core(safetyhook::Context& ctx) {
    try {
        const auto slot = game::read<uint16_t>(ctx.rsp + 0x28);
        const auto count = game::read<int64_t>(ctx.rsp + 0x30);
        if (slot && count && g_discards_left.fetch_sub(1) > 0) {
            log_leaving("discard", ctx.rcx, static_cast<uint16_t>(ctx.r9), *slot, *count, 0);
        }
    } catch (...) {
    }
}

void on_remove_core(safetyhook::Context& ctx) {
    try {
        const auto list = game::read_ptr(ctx.rsp + 0x28);
        if (!list) return;
        const auto entries = game::read_ptr(*list);
        const uint32_t n = std::min(game::read<uint32_t>(*list + 8).value_or(0), 4u);
        for (uint32_t i = 0; entries && i < n; ++i) {
            const uintptr_t e = *entries + uintptr_t{i} * 0x20;
            const auto count = game::read<int64_t>(e);
            const auto slot = game::read<uint16_t>(e + 8), bag = game::read<uint16_t>(e + 0x18);
            const auto number = game::read<uint64_t>(e + 0x10);
            if (count && slot && bag && number && g_removes_left.fetch_sub(1) > 0) {
                log_leaving("remove", ctx.rcx, *bag, *slot, *count, *number);
            }
        }
    } catch (...) {
    }
}

// An item that was about to leave a bag arrives in one: what differs between the two values. g_mutex held.
std::vector<std::string> compare_added(Span p, uint32_t own) {
    std::vector<std::string> lines;
    if (g_snapshots.empty() || p.size() <= 12 || (p.size() - 12) % kItemSize) return lines;
    for (size_t at = 12; at < p.size() && lines.size() < 4; at += kItemSize) {
        const Span got = p.subspan(at, kItemSize);
        const uint64_t number = get<uint64_t>(got, 0);
        auto s = std::find_if(g_snapshots.begin(), g_snapshots.end(), [&](const Snapshot& x) { return x.number == number; });
        const bool same = s != g_snapshots.end();
        if (!same && get<uint32_t>(p, 1) == own) {  // the game may have numbered it anew
            s = std::find_if(g_snapshots.begin(), g_snapshots.end(),
                             [&](const Snapshot& x) { return get<uint32_t>(x.value, 8) == get<uint32_t>(got, 8); });
        }
        if (s == g_snapshots.end()) continue;
        std::string diff;
        for (const uint16_t i : differing_bytes(s->value, got)) diff += std::format(" {:03X}:{:02X}>{:02X}", i, s->value[i], got[i]);
        lines.push_back(std::format("Gift log: item {} came {} as {}{}; bytes that differ (offset:then>now):{}", s->number,
                                    same ? "back" : "maybe back under another number", number,
                                    get<uint32_t>(p, 1) == own ? "" : " (to another owner)", diff.empty() ? " none" : diff));
        if (same) g_snapshots.erase(s);
    }
    return lines;
}

// When the game writes its saves, for the margin of the save barrier. Looks only.
DWORD WINAPI save_watch(LPVOID stop) {
    namespace fs = std::filesystem;
    wchar_t local[MAX_PATH * 2] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH * 2);
    if (!length || length >= MAX_PATH * 2) return 0;
    std::map<std::wstring, fs::file_time_type> seen;
    bool first = true;
    do {
        try {
            std::error_code ec, file_ec;
            for (fs::recursive_directory_iterator it(fs::path(local) / L"Pearl Abyss" / L"CD" / L"save", ec), end;
                 !ec && it != end; it.increment(ec)) {
                if (!it->is_regular_file(file_ec)) continue;
                const auto written = it->last_write_time(file_ec);
                if (file_ec) continue;
                auto& before = seen[it->path().wstring()];
                if (!first && before != written) {
                    // A slot's folder and the file, never more: the folder above is named after the account.
                    const fs::path folder = it->path().parent_path().filename();
                    const bool slot = folder.wstring().starts_with(L"slot");
                    const auto name = (slot ? folder / it->path().filename() : it->path().filename()).u8string();
                    log::info("Gift log: save file {} written {} ms ago ({} bytes)",
                              std::string(name.begin(), name.end()),
                              std::chrono::duration_cast<std::chrono::milliseconds>(fs::file_time_type::clock::now() - written)
                                  .count(),
                              it->file_size(file_ec));
                }
                before = written;
            }
            first = false;
        } catch (...) {  // a file gone while we looked
        }
    } while (WaitForSingleObject(static_cast<HANDLE>(stop), 1000) == WAIT_TIMEOUT);
    return 0;
}

bool usable_head(uintptr_t rva, const uint8_t* head, size_t n) {
    bool other_mod = false;
    const std::string why = game::head_usable(off::kImageBase + rva, head, n, &other_mod);
    if (!why.empty()) log::warn("Gift log: exe+0x{:X} not recognised: {}", rva, why);
    return why.empty();
}

}  // namespace

void items_log_install(void* stop) {
    if (g_discard_hook) return;
    if (!usable_head(kDiscardCore, kDiscardCoreHead, sizeof kDiscardCoreHead) ||
        !usable_head(kRemoveCore, kRemoveCoreHead, sizeof kRemoveCoreHead) ||
        !usable_head(kItemToValue, kItemToValueHead, sizeof kItemToValueHead) ||
        !usable_head(kValueWrite, kValueWriteHead, sizeof kValueWriteHead) ||
        !usable_head(kItemTableGet, kItemTableGetHead, sizeof kItemTableGetHead)) {
        log::warn("Gift log: off (another build of the game?)");
        return;
    }
    auto discard = safetyhook::MidHook::create(reinterpret_cast<void*>(off::kImageBase + kDiscardCore), on_discard_core);
    auto remove = safetyhook::MidHook::create(reinterpret_cast<void*>(off::kImageBase + kRemoveCore), on_remove_core);
    if (!discard || !remove) {
        log::warn("Gift log: off (a hook failed)");
        return;
    }
    g_discard_hook = std::move(*discard);
    g_remove_hook = std::move(*remove);
    if (const HANDLE thread = CreateThread(nullptr, 0, save_watch, stop, 0, nullptr)) CloseHandle(thread);
    log::info("Gift log: on ([coop] gift_log): what is thrown away or removed from a bag is written here; nothing changes");
}

void items_observe_c2s(const uint8_t* packet, size_t size) {
    if (size < 5 + 4) return;
    const uint16_t op = get<uint16_t>({packet, size}, 0);
    const Span p(packet + 5, size - 5);
    if (op == off::kOpMoveActorReq) {
        if (get<uint32_t>(p, 0) != capture_own_player_key()) return;  // our horse's
        Lock lock(g_mutex);
        g_slot = packet[2];
    } else if (op == kOpDiscardItemReq) {
        Lock lock(g_mutex);
        g_watch.on_request(p, clock_ms());
    } else if (op == kOpCreateItemFromTrItemValueCheatReq) {
        Lock lock(g_mutex);
        g_taker.on_sent(p);
    } else if (op == kOpLogoutReservedActorLogoutReq) {
        Lock lock(g_mutex);
        g_giver.on_sent(get<uint32_t>(p, 0));
    }
}

void items_observe_s2c(const uint8_t* packet, size_t size) {
    if (size < 5 + 4) return;
    const Span whole(packet, size), p = whole.subspan(5);
    switch (get<uint16_t>(whole, 0)) {
        case kOpTrNak:
            if (size == 17 && get<uint16_t>(whole, 7) == kOpCreateItemFromTrItemValueCheatReq) {
                Lock lock(g_mutex);
                g_taker.on_refused(get<uint32_t>(whole, 3));
            }
            break;
        case kOpAddItemToInventoryAck: {
            const uint32_t own = capture_own_player_key();
            std::string back;
            std::vector<std::string> lines;
            {
                Lock lock(g_mutex);
                g_watch.on_items(p, 12);
                g_taker.on_added(p, own);
                const bool ours = own && p.size() >= 5 && get<uint32_t>(p, 1) == own;  // u8 | u32 owner
                if (ours) trace_changed();
                back = trace_values(p, 12, ours);
                lines = compare_added(p, own);  // nothing unless [coop] gift_log
            }
            trace_line(back);
            for (const std::string& line : lines) log::info("{}", line);
            break;
        }
        case kOpUpdateItemDataAck:
        case kOpMercenaryInventoryItemListAck: {
            Lock lock(g_mutex);
            const bool update = get<uint16_t>(whole, 0) == kOpUpdateItemDataAck;
            g_watch.on_items(p, update ? 6 : 13);
            trace_values(p, update ? 6 : 13, false);
            if (update) trace_changed();
            break;
        }
        case kOpRemoveItemToInventoryAck: {
            const uint32_t own = capture_own_player_key();
            Lock lock(g_mutex);
            g_watch.on_removed(p, own);
            trace_changed();
            break;
        }
        case kOpDiscardItemAck:
        case kOpDiscardItemNak: {
            const uint32_t own = capture_own_player_key();
            if (get<uint16_t>(whole, 0) == kOpDiscardItemNak && p.size() >= 8 && get<uint32_t>(p, 0) == own) {
                trace_line(std::format("Trace gifts: the game refused a throw (error 0x{:08X})", get<uint32_t>(p, 4)));
            }
            Lock lock(g_mutex);
            g_watch.on_answer(p, own, get<uint16_t>(whole, 0) == kOpDiscardItemAck);
            break;
        }
        case off::kOpActorLoadDataAck: {
            Lock lock(g_mutex);
            g_watch.on_load(p);
            break;
        }
        case off::kOpRemoveActorAck: {  // u8 | u32 0 | u8 reason | n x u32 key
            Lock lock(g_mutex);
            for (size_t at = 6; at + 4 <= p.size(); at += 4) g_giver.on_object_removed(get<uint32_t>(p, at), p[5]);
            break;
        }
        default: break;
    }
}

void items_tick(bool in_world, uint32_t) {
    const uint32_t now = clock_ms();
    const bool can_create = in_world && !sniffer_world_loading();
    const bool pressed = key_pressed();
    trace_save_writes();
    std::optional<ThrowWatch::Thrown> thrown;
    std::vector<Giver::Event> gives;
    std::vector<Taker::Event> takes;
    uint8_t slot;
    {
        Lock lock(g_mutex);
        thrown = g_watch.take(now);
        if (pressed) g_taker.press();
        gives = g_giver.tick(now);
        takes = g_taker.tick(now, can_create);
        slot = g_slot;
    }
    if (thrown) on_thrown(*thrown, now);
    for (const auto& e : gives) on_give(e, slot);
    for (const auto& e : takes) on_take(e, slot);
}

std::optional<std::vector<uint8_t>> items_take_outgoing() {
    Lock lock(g_mutex);
    auto& out = g_giver.out.empty() ? g_taker.out : g_giver.out;
    if (out.empty()) return std::nullopt;
    Bytes b = encode(out.front());
    out.pop_front();
    return b;
}

void items_on_message(const std::vector<uint8_t>& bytes, uint32_t) {
    const uint32_t now = clock_ms();
    const auto m = decode(bytes);
    if (!m) {
        if (may_log()) log::warn("Items: a message we do not understand ({} bytes)", bytes.size());
        return;
    }
    {
        Lock lock(g_mutex);
        // Our own words coming back (cdmp_peer). A Take of an offer from before a restart is answered: Gone.
        if (m->type != Type::Take && g_giver.mine(m->id)) return;
        if (m->type == Type::Take) g_giver.on_take(m->id);
        else if (m->type == Type::Grant) g_taker.on_grant(m->id, now);
        else if (m->type == Type::Gone) g_taker.on_gone(m->id);
        if (m->type != Type::Offer || !g_taker.wants(m->id, now)) return;
    }
    // Whatever they say it is: our own game's data decides whether it can exist here.
    const auto facts = look_up(m->key).facts;
    if (const char* why = why_not(facts, 0, m->count)) {
        if (may_log()) log::info("Items: the other player offers {} x item {}: ignored, {}", m->count, m->key, why);
        return;
    }
    Lock lock(g_mutex);
    g_taker.add(*m, now, facts->capped);
}

void items_reset() {
    Lock lock(g_mutex);
    g_giver.reset();
    g_taker.reset();
}

}  // namespace cdmp::net
