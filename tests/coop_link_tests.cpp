// The co-op link (coop.cpp) between a real ClientSession and a scripted other player, with stand-ins
// for every game function it calls: connecting, sharing, lost links, loading screens, full channels.
// A new call in coop.cpp needs its stand-in here (the linker says which).
// -v prints every step; -q 3000 makes 3000 bad-link runs of the last part instead of 200.
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "common/client_session.h"
#include "common/share_gate.h"
#include "mod/game/actor_lookup.h"
#include "mod/input/pad.h"
#include "mod/log.h"
#include "mod/net/boss_share.h"
#include "mod/net/coop.h"
#include "mod/net/enemy_relay.h"
#include "mod/net/fx_relay.h"
#include "mod/net/guest_hits.h"
#include "mod/net/item_gift.h"
#include "mod/net/local_capture.h"
#include "mod/net/loot_twin.h"
#include "mod/net/menu_pause.h"
#include "mod/net/native_suppress.h"
#include "mod/net/pair_share.h"
#include "mod/net/player_hits.h"
#include "mod/net/puppet_minimap.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/share_state.h"
#include "mod/net/story_share.h"
#include "mod/net/time_sync.h"
#include "mod/net/troc_sniffer.h"
#include "mod/net/voice_chat.h"
#include "mod/net/weather_sync.h"
#include "mod/render/hud.h"
#include "mod/save_backup_task.h"

using Bytes = std::vector<uint8_t>;
static bool g_verbose = false;
static std::vector<std::string> g_calls;       // what reached the modules, in order
static std::vector<std::string> g_notices;     // the Story notice's texts
static cdmp::SaveBackupState g_backup = cdmp::SaveBackupState::NotStarted;
static cdmp::net::EventSink g_sink;
static std::deque<Bytes> g_story_out, g_boss_out, g_item_out, g_pair_out;
static int g_enemy_endless = 0;                // bytes of each of an endless supply of enemy messages
static bool g_capture_ready = false;
static std::vector<std::string> g_chat;        // the Chat notice's texts
static uint32_t g_area = 0;                    // what our game calls our area
static cdmp::net::OwnLife g_life;                         // our deaths and revives so far
static cdmp::net::Kills g_kills;                          // our kills so far
static uint32_t g_own = 0;                                // our player's key
static bool g_takes = false;                              // our game takes requests of ours
static std::vector<uint8_t> g_request;                    // the last one
static int g_requests = 0;                                // the ones offered to it
static bool g_duel = false;                               // what the blows module was last told
static int64_t g_hp = 0;                                  // our health, x1000
static bool g_scene = false, g_loading = false, g_own_fight = false, g_menu = false;
static bool g_linked = false, g_zone_linked = false, g_marks_hidden = false;  // what the modules were last told
static float g_spawn_x = 0;                    // where the other player's character was last loaded
static std::optional<cdmp::net::AimAngles> g_aim;  // our character's aim as the game has it
static int g_new_characters = 0;               // times what is kept of their horse was forgotten

// The run over a bad link: numbered messages, counted from 0 again at each reset.
struct Counted {
    uint8_t out = 0, in = 0;
    void reset() { out = in = 0; }
};
static bool g_run = false;
static bool g_tick_now = false;
static int g_run_failed = 0;
static size_t g_run_steps = 0;
static Counted g_story, g_boss, g_item;
static std::map<uint32_t, uint8_t> g_copies;  // the copies the enemy module has, and their last health
static void run_check(bool ok, const char* what) {
    if (!ok && g_run_failed++ < 20) std::printf("   FAIL %s\n", what);
}
static void run_message(Counted& c, const Bytes& b, const char* what) {
    run_check(b.size() == 1 && b[0] == c.in, what);
    ++c.in, ++g_run_steps;
}
static uint32_t copy_at(const Bytes& b, size_t at) {
    uint32_t k = 0;
    std::memcpy(&k, b.data() + at, 4);
    return k;
}

static std::string hex(const Bytes& b) {
    std::string s;
    char t[4];
    for (size_t i = 0; i < b.size() && i < 8; ++i) std::snprintf(t, sizeof t, "%02X", b[i]), s += t;
    return s;
}
static void call(const std::string& s) {
    g_calls.push_back(s);
    if (g_verbose) std::printf("      call %s\n", s.c_str());
}
static const char* role_name() {
    switch (cdmp::net::story_role()) {
        case cdmp::net::StoryRole::Host: return "Host";
        case cdmp::net::StoryRole::Guest: return "Guest";
        default: return "Off";
    }
}
static std::optional<Bytes> pop(std::deque<Bytes>& q) {
    if (q.empty()) return std::nullopt;
    Bytes b = std::move(q.front());
    q.pop_front();
    return b;
}

namespace cdmp {
namespace log {
void write(Level, std::string_view t) {
    if (g_verbose) std::printf("      log  %.*s\n", static_cast<int>(t.size()), t.data());
}
}  // namespace log
void save_backup_start_once(bool) {
    if (g_backup == SaveBackupState::NotStarted) g_backup = SaveBackupState::Running;
}
SaveBackupState save_backup_state() { return g_backup; }
namespace game {
std::optional<proto::Vec3> actor_world_position(uint32_t) { return std::nullopt; }
}
static std::optional<render::RevivePrompt> g_prompt;
static revive::Scene g_death;             // what the game's memory shows of our death
static std::vector<revive::Rescue::Act> g_acts;  // what was asked of the game's death screen
namespace input {
bool revive_held() { return false; }
}
namespace render {
void hud_revive(std::optional<RevivePrompt> p) { g_prompt = std::move(p); }
void hud_notice(NoticeSlot slot, std::string text, bool, unsigned, bool) {
    if (slot == NoticeSlot::Chat) g_chat.push_back(text);
    if (slot != NoticeSlot::Story) return;
    if (g_verbose) std::printf("      hud  \"%s\"\n", text.c_str());
    g_notices.push_back(std::move(text));
}
}  // namespace render
namespace net {
// story, boss, items, pairs
void story_tick(bool, uint32_t) { if (g_run && g_tick_now && story_role() == StoryRole::Host) g_story_out.push_back({g_story.out++}); }
void boss_tick(bool, uint32_t) { if (g_run && g_tick_now) g_boss_out.push_back({g_boss.out++}); }
void items_tick(bool, uint32_t) { if (g_run && g_tick_now) g_item_out.push_back({g_item.out++}); }
void pairs_tick(bool, uint32_t) {}
std::optional<Bytes> story_take_outgoing() { return pop(g_story_out); }
std::optional<Bytes> boss_take_outgoing() { return pop(g_boss_out); }
std::optional<Bytes> items_take_outgoing() { return pop(g_item_out); }
std::optional<Bytes> pairs_take_outgoing() { return pop(g_pair_out); }
void story_on_message(const Bytes& b, uint32_t) {
    if (g_run) return run_check(story_role() == StoryRole::Guest, "a quest step while not the guest of a shared story"),
                      run_message(g_story, b, "quest steps in order from 0");
    call("story " + hex(b) + " as " + role_name()); }
void boss_on_message(const Bytes& b, uint32_t) {
    if (g_run) return run_check(story_shared(), "a boss message while not sharing"), run_message(g_boss, b, "boss messages in order from 0");
    call("boss " + hex(b) + " as " + role_name()); }
void items_on_message(const Bytes& b, uint32_t) {
    if (g_run) return run_message(g_item, b, "items in order from 0");
    call("item " + hex(b)); }
void pairs_on_message(const Bytes& b, uint32_t) { call("pair " + hex(b)); }
std::optional<Bytes> subtitles_take_outgoing() { return std::nullopt; }
std::optional<std::string> subtitles_on_message(const Bytes&, uint32_t, const std::string&) { return std::nullopt; }
void voice_listen() {}
std::optional<Bytes> voice_take_outgoing(uint32_t) { return std::nullopt; }
void voice_on_message(const Bytes&, uint32_t, const std::string&) {}
void story_reset() {
    g_story.reset(), g_story_out.clear();
    if (g_run) return run_check(story_role() == StoryRole::Off, "reset with the role on");
    call(std::string("story_reset as ") + role_name()); }
void boss_reset() {
    g_boss.reset(), g_boss_out.clear();
    if (g_run) return;
    call(std::string("boss_reset as ") + role_name()); }
void items_reset() {
    g_item.reset(), g_item_out.clear();
    if (g_run) return;
    call("items_reset"); }
void pairs_reset() { call("pairs_reset"); }
// enemies
std::optional<std::pair<proto::RelKind, Bytes>> enemy_take_outgoing() {
    if (!g_enemy_endless) return std::nullopt;
    return std::pair{proto::RelKind::EnemyState, Bytes(static_cast<size_t>(g_enemy_endless), 1)};
}
void enemy_on_spawn(const Bytes& b) {
    if (g_run) return run_check(g_copies.emplace(copy_at(b, 0), b[4]).second, "an enemy that is already here");
    call("enemy_spawn " + hex(b)); }
void enemy_on_twin(const Bytes& b) {
    if (g_run) return run_check(g_copies.count(copy_at(b, 0)) != 0, "a twin before its enemy");
    call("enemy_twin " + hex(b)); }
void enemy_on_people(const Bytes& b) { if (!g_run) call("enemy_people " + hex(b)); }
void enemy_on_pose(const Bytes& b) { if (!g_run) call("enemy_pose " + hex(b)); }
void enemy_on_remove(const Bytes& b) {
    if (g_run) return void(g_copies.erase(copy_at(b, 0)));
    call("enemy_remove " + hex(b)); }
void enemy_on_state(const Bytes& b, uint64_t) {
    if (g_run) {
        run_check(g_copies.count(copy_at(b, 2)) != 0, "health before its enemy");
        g_copies[copy_at(b, 2)] = b[6];
        return;
    }
    call("enemy_state " + hex(b)); }
void enemy_reset_partner() {
    g_copies.clear();
    if (g_run) return;
    call("enemy_reset"); }
void enemy_set_linked(bool on) { g_linked = on; }
void enemy_tick() {}
std::vector<proto::GameEvent> enemy_host_tick() { return {}; }
std::vector<proto::GameEvent> enemy_take_actions() { return {}; }
void enemy_on_event(const proto::GameEvent&, int64_t, uint64_t) {}
std::optional<proto::EnemyZoneMsg> enemy_zone_update() { return std::nullopt; }
proto::EnemyZoneMsg enemy_on_zone_request(const proto::EnemyZoneMsg& m) { return m; }
void loot_tick() {}
std::optional<proto::EnemyZoneMsg> suppress_tick(const ZoneInput& in) { g_zone_linked = in.linked; return std::nullopt; }
void suppress_on_answer(const proto::EnemyZoneMsg&) {}
std::optional<proto::EnemyZoneMsg> suppress_stop(bool) { return std::nullopt; }
bool suppress_zone_on() { return false; }
size_t suppress_hidden_count() { return 0; }
std::string suppress_hud_text() { return {}; }
std::vector<std::string> enemy_mark_lines() { return {"copies: none"}; }
bool capture_own_mounted() { return false; }
// hits, capture, time
int64_t hits_own_hp() { return g_hp; }
int64_t hits_own_hp_max() { return 0; }
bool hits_vary_own_hp(int64_t delta) { g_hp += delta; return true; }
void hits_set_duel(bool on) { g_duel = on; }
void hits_on_event(const proto::GameEvent&, uint64_t) {}
std::vector<proto::GameEvent> hits_take_events() { return {}; }
std::vector<proto::GameEvent> guest_hits_take_events() { return {}; }
std::vector<int32_t> guest_hits_take_duel_blows() { return {}; }
void guest_hits_on_event(const proto::GameEvent&, uint64_t) {}
void guest_hits_set_duel(bool) {}
bool apply_remote_damage(const Bytes&) { return true; }
bool capture_resend_last_action() { return false; }
void capture_resend_bag() {}
void capture_note_in_world(bool) {}
void capture_set_sink(EventSink s) { g_sink = std::move(s); }
std::optional<proto::SpawnInfo> capture_spawn_info(const proto::Vec3&, const proto::Quat&) { return std::nullopt; }
Fish capture_fish() { return {}; }
Kills capture_kills() { return g_kills; }
OwnLife capture_own_life() { return g_life; }
uint64_t capture_game_clock_ms() { return 0; }
uint32_t capture_horse_present() { return 0; }
uint32_t capture_pet_present() { return 0; }
std::optional<proto::PetInfo> capture_pet_info() { return std::nullopt; }
uint32_t capture_own_player_key() { return g_own; }
uint32_t capture_template_generation() { return 0; }
uint64_t event_timestamp(const proto::GameEvent&) { return 0; }
std::optional<proto::GameEvent> time_sync_tick(uint32_t) { return std::nullopt; }
void time_sync_on_event(const proto::GameEvent&) {}
std::optional<proto::GameEvent> weather_sync_tick(uint32_t) { return std::nullopt; }
void weather_sync_on_event(const proto::GameEvent&) {}
void menu_pause_set_active(bool) {}
revive::Scene death_scene() { return g_death; }
void death_scene_ask(revive::Rescue::Act act) { g_acts.push_back(act); }
bool death_scene_end() {
    g_acts.push_back(revive::Rescue::Act::EndScene);
    return true;
}
std::string death_scene_diag() { return {}; }
bool sniffer_world_loading() { return g_loading; }
bool menu_open() { return g_menu; }
bool puppet_local_paused() { return false; }
uint32_t capture_area() { return g_area; }
bool boss_cutscene() { return g_scene; }
bool boss_fight_here() { return g_own_fight; }
bool sniffer_inject_c2s(Bytes b) { ++g_requests; g_request = std::move(b); return g_takes; }
void VoiceChat::on_packet(std::span<const uint8_t>, uint32_t) {}
void VoiceChat::reset() {}
// the other player's character
static bool g_puppet = false, g_waits = false;
bool puppet_waits_for_action(const proto::SpawnInfo&) { return g_waits; }
bool puppet_spawn(const proto::SpawnInfo& s) { call("puppet_spawn"); g_spawn_x = s.pos.x; return g_puppet = true; }
bool puppet_remove() { return std::exchange(g_puppet, false); }
bool puppet_spawned() { return g_puppet; }
bool puppet_take_reload_request() { return false; }
std::optional<proto::Vec3> puppet_take_reload_at() { return std::nullopt; }
void puppet_forget() { g_puppet = false; }
void puppet_pet(std::optional<proto::PetInfo>) {}
void puppet_forget_their_horse() { ++g_new_characters; }
void puppet_bag(const std::vector<uint8_t>&, uint64_t) {}
void puppet_bag_reset() {}
std::optional<proto::Vec3> puppet_position() { return std::nullopt; }
std::optional<proto::Vec3> puppet_position_with_them() { return std::nullopt; }
std::optional<proto::Vec3> puppet_remote_position() { return std::nullopt; }
void puppet_event(const proto::GameEvent&, int64_t, uint64_t) {}
std::optional<AimAngles> puppet_own_aim() { return g_aim; }
void puppet_aim(AimAngles a) {
    char t[64];
    std::snprintf(t, sizeof t, "aim %.2f %.2f", a.yaw, a.pitch);
    call(t);
}
bool fx_on_event(std::span<const uint8_t>, int64_t, uint64_t) { return false; }
void fx_copy_loaded() {}
void fx_new_partner() {}
void puppet_note_pre_action(const proto::GameEvent&) {}
void puppet_note_remote_position(const proto::Vec3&) {}
void puppet_log_key_context(const proto::SpawnInfo&) {}
void puppet_map_pin(uint32_t, const std::optional<proto::Vec3>&, bool) {}
void puppet_ping_pin(uint32_t, const std::optional<proto::Vec3>&) {}
void puppet_set_offset(float) {}
float puppet_offset_m() { return 0; }
int puppet_minimap_offset() { return 0; }
void puppet_marks_set_hidden(bool on) { g_marks_hidden = on; }
bool puppet_marks_hidden() { return g_marks_hidden; }
}  // namespace net
}  // namespace cdmp

using namespace cdmp;
using proto::RelKind;

static int g_failed = 0;
static void expect(bool ok, const std::string& what) {
    std::printf("   %s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++g_failed;
}
static size_t count(const std::string& s) {
    size_t n = 0;
    for (const auto& c : g_calls) n += c == s;
    return n;
}
static size_t starting(const std::string& s) {
    size_t n = 0;
    for (auto& c : g_calls) n += c.rfind(s, 0) == 0;
    return n;
}
static int at(const std::string& s) {
    for (size_t i = 0; i < g_calls.size(); ++i) {
        if (g_calls[i] == s) return static_cast<int>(i);
    }
    return -1;
}
static std::string last_notice() { return g_notices.empty() ? "(none)" : g_notices.back(); }

// Us (the real CoopLink) and them (a session the test drives by hand).
struct World {
    std::vector<Bytes> to_us, to_them;
    std::vector<ReliableChannel::Message> got;  // reliable messages that reached them
    bool cut = false;                            // nothing we send reaches them
    std::string their_name;
    ClientSession::Role our_role;
    ClientSession us;
    std::unique_ptr<ClientSession> them;
    std::unique_ptr<net::CoopLink> link;
    std::optional<proto::Vec3> pos = proto::Vec3{1000, 0, 1000};
    uint32_t now = 100000;

    World(ClientSession::Role role, std::string name, bool our_box)
        : their_name(std::move(name)),
          our_role(role),
          us("Me", 1, [this](const Bytes& b) { if (!cut) to_them.push_back(b); }, {}, role) {
        g_calls.clear();
        g_notices.clear();
        g_new_characters = 0;
        g_story_out.clear(), g_boss_out.clear(), g_item_out.clear(), g_pair_out.clear();
        g_enemy_endless = 0;
        link = std::make_unique<net::CoopLink>(us, 250, 0.0f, false);
        link->set_strict_roles(true);
        link->set_share_story(our_box);
        restart_them();
    }
    // A new process on their side: new nonce, nothing remembered.
    void restart_them() {
        got.clear();
        them = std::make_unique<ClientSession>(
            their_name, 1, [this](const Bytes& b) { to_us.push_back(b); }, ClientSession::EventFn{},
            our_role == ClientSession::Role::Responder ? ClientSession::Role::Initiator : ClientSession::Role::Responder);
        them->set_game_handlers({}, [this](const ReliableChannel::Message& m, uint32_t) { got.push_back(m); });
    }
    void their_loop() {
        auto in = std::move(to_them);
        to_them.clear();
        for (auto& b : in) them->on_datagram(b, now);
        them->tick(now);
    }
    // run_network's receive loop, without the update() behind it.
    void our_receive() {
        while (!to_us.empty()) {
            auto in = std::move(to_us);
            to_us.clear();
            for (auto& b : in) us.on_datagram(b, now);
        }
    }
    void our_update() {
        us.tick(now);
        link->update(pos, {}, now);
    }
    void run(uint32_t ms, uint32_t step = 20) {
        for (uint32_t t = 0; t < ms; t += step) {
            now += step;
            their_loop();
            our_receive();
            our_update();
        }
    }
    void they_send(RelKind k, Bytes b) { them->send_reliable(k, b, now); }
};

// Every kind of message and event, of any length and content, from the other player through the real CoopLink, both
// roles, sharing: nothing crashes (-DCDMP_ASAN=ON: nothing is read past its end), and the link still works after.
static void junk_from_them(ClientSession::Role role) {
    uint32_t seed = 0x9E3779B9;
    const auto roll = [&](uint32_t below) {
        seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
        return seed % below;
    };
    g_backup = SaveBackupState::Done;
    World w(role, "Friend", true);
    net::coop_set_ready();
    w.run(200);
    w.they_send(RelKind::Share, {3});
    w.run(200);
    proto::SpawnInfo info;
    info.pos = {100, 200, 300}, info.user = Bytes(300, 1), info.body = Bytes(300, 2);
    const std::vector<Bytes> seeds = {
        proto::encode_spawn(info),
        quick_chat::encode({quick_chat::Kind::Ping, 0, {1, 2, 3}}),
        revive::encode({revive::Type::Down, 1}),
        minigames::encode({minigames::Type::DuelStart, 0, 1, 0, 0.0f}),
        PlayerPlace::encode({100, false}),
        proto::encode_enemy_zone({proto::EnemyZoneMsg::kOn, 1, 150.0f, {}}),
        Bytes{3},
    };
    const auto junk = [&](size_t max) {
        Bytes b;
        if (roll(2)) {
            b = seeds[roll(static_cast<uint32_t>(seeds.size()))];
            for (uint32_t k = roll(4); k; --k) b[roll(static_cast<uint32_t>(b.size()))] = static_cast<uint8_t>(roll(256));
            if (roll(4) == 0) b.resize(roll(static_cast<uint32_t>(b.size() + 8)));
        } else {
            b.resize(roll(roll(20) ? 48 : static_cast<uint32_t>(max)));
            for (auto& c : b) c = static_cast<uint8_t>(roll(256));
        }
        return b;
    };
    bool placed = true;
    for (int i = 0; i < 1500; ++i) {
        for (int n = 0; n < 4; ++n) {
            w.they_send(static_cast<RelKind>(1 + roll(proto::kMaxRelKind + 2)), junk(4000));
            proto::GameEvent ev{static_cast<proto::EventKind>(1 + roll(proto::kMaxEventKind + 2)), junk(proto::kMaxEventPayload)};
            if (ev.payload.size() > proto::kMaxEventPayload) ev.payload.resize(proto::kMaxEventPayload);
            w.them->send_event(std::move(ev), w.now);
        }
        w.run(100, 100);
        placed &= std::fabs(g_spawn_x) <= proto::kMaxWorldCoord;
        if (roll(100) == 0) w.they_send(RelKind::Share, {3});
    }
    expect(placed, "their character is never put outside the world");
    expect(count("puppet_spawn") > 0 && starting("item ") > 0, "and some of it gets as far as the modules");
    w.run(20000);
    expect(w.us.state() == ClientSession::State::Connected, "still connected");
    g_chat.clear();
    w.they_send(RelKind::Chat, quick_chat::encode({quick_chat::Kind::Message, 0, {}}));
    w.run(200);
    expect(!g_chat.empty(), "and a real message still arrives");
}

// Both roles against a friend with the same gate, over a link that loses, doubles, delays and reorders,
// with cuts, restarts on both sides, other friends, loading screens, and backups that end late or fail.
static void bad_link(uint32_t run) {
    uint32_t seed = run * 7919 + 1;
    const auto roll = [&](uint32_t below) {
        seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
        return seed % below;
    };
    struct Datagram { uint32_t due; bool to_us; Bytes bytes; };
    std::vector<Datagram> wire;
    uint32_t now = 0u - roll(120000), cut_until = now;
    bool calm = false;
    const auto send = [&](bool to_us, const Bytes& b) {
        if (!calm && (static_cast<int32_t>(cut_until - now) > 0 || roll(100) < 25)) return;
        for (int n = !calm && roll(20) == 0 ? 2 : 1; n; --n) wire.push_back({now + roll(calm ? 30 : 400), to_us, b});
    };
    const bool host = run % 2 == 0;
    const auto role = [&](bool h) { return h ? ClientSession::Role::Responder : ClientSession::Role::Initiator; };
    // Us.
    std::unique_ptr<ClientSession> us;
    std::unique_ptr<net::CoopLink> link;
    bool our_box = false, our_backup_ok = false, in_world = true;
    uint32_t our_backup_ms = 0;
    const auto start_us = [&] {
        link.reset();
        g_story.reset(), g_boss.reset(), g_item.reset(), g_copies.clear();
        g_story_out.clear(), g_boss_out.clear(), g_item_out.clear();
        us = std::make_unique<ClientSession>("Me", 1, [&](const Bytes& b) { send(false, b); }, ClientSession::EventFn{}, role(host));
        link = std::make_unique<net::CoopLink>(*us, 250, 0.0f, false);
        link->set_strict_roles(true);
        link->set_share_story(our_box);
        our_backup_ok = roll(4) != 0;
        our_backup_ms = now + roll(20000);
        g_backup = SaveBackupState::NotStarted;
    };
    // Them.
    struct {
        ShareGate gate;
        bool ok = false;
        uint32_t backup_ms = 0, epoch = 0;
        std::unique_ptr<ClientSession> s;
        Counted story, boss, item;
        std::map<uint32_t, uint8_t> enemies;
        uint32_t next_enemy = 1;
        bool on() const { return epoch && gate.state() == ShareGate::State::Sharing; }
    } them;
    const auto them_sync = [&](uint32_t t) {
        const uint32_t e = them.s->state() == ClientSession::State::Connected ? them.s->epoch() : 0;
        if (e != them.epoch) {
            them.epoch = e;
            them.gate.on_link(t);
            them.story.reset(), them.boss.reset(), them.item.reset(), them.enemies.clear();
        }
    };
    const auto due = [&](uint32_t ms) { return static_cast<int32_t>(now - ms) >= 0; };
    const auto them_answer = [&](uint32_t t) {
        const bool before = them.on();
        them.gate.backup = !due(them.backup_ms) ? ShareGate::Backup::Pending : them.ok ? ShareGate::Backup::Done : ShareGate::Backup::Failed;
        if (them.epoch && them.gate.answer_due(t) && them.s->send_reliable(RelKind::Share, them.gate.encode(), t)) them.gate.on_sent(t);
        if (before && !them.on()) them.story.reset(), them.boss.reset();
    };
    const auto start_them = [&](bool someone_else) {
        if (someone_else) them.gate.mine = roll(4) != 0;
        them.gate = {.mine = them.gate.mine};
        them.ok = roll(4) != 0;
        them.backup_ms = now + roll(20000);
        them.epoch = 0;
        them.story.reset(), them.boss.reset(), them.item.reset(), them.enemies.clear();
        them.s = std::make_unique<ClientSession>(roll(2) ? "A" : "", 1, [&](const Bytes& b) { send(true, b); }, ClientSession::EventFn{}, role(!host));
        them.s->set_game_handlers({}, [&](const ReliableChannel::Message& m, uint32_t t) {
            them_sync(t);
            if (m.kind == RelKind::Share) {
                const bool before = them.on();
                them.gate.on_message(m.bytes);
                them_answer(t);
                if (before && !them.on()) them.story.reset(), them.boss.reset();
            } else if (m.kind == RelKind::Story) {
                run_check(them.on() && host, "a quest step reached a friend who does not share");
                run_message(them.story, m.bytes, "our quest steps in order from 0");
            } else if (m.kind == RelKind::Boss) {
                run_check(them.on(), "a boss message reached a friend who does not share");
                run_message(them.boss, m.bytes, "our boss messages in order from 0");
            } else if (m.kind == RelKind::Item) {
                run_message(them.item, m.bytes, "our items in order from 0");
            }
        });
    };
    our_box = roll(4) != 0;
    start_us();
    start_them(true);
    uint32_t last_start = now, stalled[2] = {now, now};
    for (uint32_t t = 0; t < 100000; t += 20) {
        now += 20;
        calm = t >= 60000;
        if (!calm && now - last_start > 6000 && roll(500) == 0) {
            wire.clear();  // a game takes longer to start again than a datagram to arrive
            if (roll(3)) start_them(roll(2) == 0); else start_us();
            last_start = now;
        }
        if (!calm && roll(700) == 0) cut_until = now + roll(12000);
        if (calm) in_world = true;
        else if (roll(300) == 0) in_world = !in_world;
        g_tick_now = t % 500 == 0;
        // A loading screen can hold a game's network loop for seconds: all that came is then handled at once.
        for (uint32_t& until : stalled) if (calm) until = now; else if (roll(1000) == 0) until = now + roll(9000);
        const bool we_run = due(stalled[0]), they_run = due(stalled[1]);
        std::vector<Datagram> in;
        for (size_t k = wire.size(); k-- > 0;) {  // the latest first: reordered
            if (!due(wire[k].due) || !(wire[k].to_us ? we_run : they_run)) continue;
            in.push_back(std::move(wire[k]));
            wire.erase(wire.begin() + static_cast<ptrdiff_t>(k));
        }
        std::stable_sort(in.begin(), in.end(), [](const auto& a, const auto& b) { return static_cast<int32_t>(a.due - b.due) < 0; });
        // Them.
        if (they_run) {
            for (const auto& d : in) if (!d.to_us) them.s->on_datagram(d.bytes, now);
            them.s->tick(now);
            them_sync(now);
            them_answer(now);
            if (g_tick_now && them.epoch) {
                if (them.on()) {
                    if (!host) them.s->send_reliable(RelKind::Story, {them.story.out++}, now);
                    them.s->send_reliable(RelKind::Boss, {them.boss.out++}, now);
                }
                them.s->send_reliable(RelKind::Item, {them.item.out++}, now);
            }
        }
        if (they_run && !host && them.epoch && t < 95000 && roll(10) == 0) {
            const auto enemy = [&](uint32_t k) { Bytes b(4); std::memcpy(b.data(), &k, 4); return b; };
            const uint32_t what = roll(10);
            if (what < 3 && them.enemies.size() < 24) {
                const uint32_t k = them.next_enemy++;
                Bytes b = enemy(k);
                b.push_back(100);
                them.enemies[k] = 100;
                them.s->send_reliable(RelKind::EnemySpawn, b, now);
                them.s->send_reliable(RelKind::EnemyTwin, b, now);
            } else if (!them.enemies.empty()) {
                auto it = std::next(them.enemies.begin(), roll(static_cast<uint32_t>(them.enemies.size())));
                Bytes b = enemy(it->first);
                if (what < 5) {
                    them.s->send_reliable(RelKind::EnemyRemove, b, now);
                    them.enemies.erase(it);
                } else {
                    it->second = static_cast<uint8_t>(roll(100));
                    b.insert(b.begin(), {0x30, 0x09});
                    b.push_back(it->second);
                    them.s->send_reliable(RelKind::EnemyState, b, now);
                }
            }
        }
        // Us: the receive loop, then the update.
        if (g_backup == SaveBackupState::Running && due(our_backup_ms)) {
            g_backup = our_backup_ok ? SaveBackupState::Done : SaveBackupState::Failed;
        }
        if (we_run) {
            for (const auto& d : in) if (d.to_us) us->on_datagram(d.bytes, now);
            us->tick(now);
            link->update(in_world ? std::optional(proto::Vec3{1000, 0, 1000}) : std::nullopt, {}, now);
        }
        run_check(!net::story_shared() || (our_box && g_backup == SaveBackupState::Done), "sharing without our own box and backup");
        run_check(!net::story_shared() || us->state() == ClientSession::State::Connected, "sharing with nobody");
        run_check(!them.on() || (them.gate.mine && them.ok && due(them.backup_ms)), "they share without their box and backup");
    }
    const bool both = our_box && our_backup_ok && them.gate.mine && them.ok;
    run_check(us->state() == ClientSession::State::Connected && them.epoch, "connected at the end");
    run_check(net::story_shared() == both && them.on() == both, "both sides agree at the end");
    run_check(g_copies == them.enemies, "the same enemies with the same health at the end");
}

int main(int argc, char** argv) {
    g_verbose = argc > 1 && std::strcmp(argv[1], "-v") == 0;
    const auto Host = ClientSession::Role::Responder, Guest = ClientSession::Role::Initiator;
    (void)Guest;

    std::printf("1. our game's hooks are not in yet (or never will be): nothing may look shared\n");
    {
        g_backup = SaveBackupState::Done;
        World w(Host, "Friend", true);
        w.run(200);
        w.they_send(RelKind::Share, {3});
        w.run(200);
        bool said_ready = false;
        for (auto& m : w.got) said_ready |= m.kind == RelKind::Share && m.bytes == Bytes{3};
        expect(!said_ready, "we do not tell the friend we are ready");
        expect(net::story_role() == net::StoryRole::Off, "our role stays off");
        net::coop_set_ready();
        w.run(200);
        expect(net::story_role() == net::StoryRole::Host, "on as soon as our game is up");
        std::printf("   on screen: %s\n", last_notice().c_str());
    }
    std::printf("2. guest: the host's backup is the last one ready; its first quest step right behind its yes\n");
    {
        g_backup = SaveBackupState::Done;
        World w(Guest, "Host", true);
        w.run(200);
        w.they_send(RelKind::Share, {1});
        w.run(200);
        w.they_send(RelKind::Share, {3});
        w.they_send(RelKind::Story, {0x51});
        w.they_send(RelKind::Boss, {0xB0});
        w.run(200);
        expect(count("story 51 as Guest") == 1, "the quest step arrives");
        expect(count("boss B0 as Guest") == 1, "the boss message arrives");
        // Link lost: everything reset once, with the role already off.
        g_calls.clear();
        w.them->disconnect(w.now);
        w.our_receive();
        w.our_update();
        w.our_update();
        expect(net::story_role() == net::StoryRole::Off, "off when the link is lost");
        expect(count("story_reset as Off") == 1 && count("boss_reset as Off") == 1 && count("items_reset") == 1 &&
                   count("pairs_reset") == 1 && count("enemy_reset") == 1,
               "every module reset exactly once, after the role went off");
    }
    std::printf("3. host: the guest crashed and came back before our timeout; its first messages in the same loop\n");
    {
        World w(Host, "Friend", true);
        w.run(200);
        w.they_send(RelKind::Share, {3});
        w.run(200);
        expect(net::story_role() == net::StoryRole::Host, "sharing before");
        g_calls.clear();
        w.restart_them();
        w.to_us.clear(), w.to_them.clear();
        w.now += 4000;
        w.them->tick(w.now);  // Hello
        for (int i = 0; i < 4; ++i) {  // our receive loop is still running when their first messages come
            for (auto& b : std::exchange(w.to_us, {})) w.us.on_datagram(b, w.now);
            auto in = std::exchange(w.to_them, {});
            for (auto& b : in) w.them->on_datagram(b, w.now);
            if (i == 0) {
                w.they_send(RelKind::Share, {3});
                w.they_send(RelKind::Item, {0x17});
            }
        }
        w.our_update();
        expect(at("items_reset") >= 0 && at("items_reset") < at("item 17"), "the item offer comes after the reset, not before");
        expect(count("story_reset as Off") == 1 && count("boss_reset as Off") == 1, "quests and bosses start afresh");
        w.run(1000);
        expect(net::story_role() == net::StoryRole::Host, "sharing again within a second");
        bool said_ready = false;
        for (auto& m : w.got) said_ready |= m.kind == RelKind::Share && m.bytes == Bytes{3};
        expect(said_ready, "and the friend has our yes again");
        for (auto& t : g_notices) expect(t.find("has not turned it on") == std::string::npos, "no false warning: " + t);
    }
    std::printf("4. host: a friend without a player name comes back with the box cleared\n");
    {
        World w(Host, "", true);
        w.run(200);
        w.they_send(RelKind::Share, {3});
        w.run(200);
        expect(net::story_role() == net::StoryRole::Host, "sharing before");
        w.restart_them();
        w.to_us.clear(), w.to_them.clear();
        w.now += 4000;
        w.run(200);  // connected again, no answer yet
        expect(net::story_role() == net::StoryRole::Off, "the old yes does not count");
        const auto before = g_notices.size();
        w.run(3000);
        bool warned = false;
        for (size_t i = before; i < g_notices.size(); ++i) warned |= !g_notices[i].empty();
        expect(!warned, "nothing told while the answer may still come");
        w.they_send(RelKind::Share, {0});
        w.run(200);
        std::printf("   on screen: %s\n", last_notice().c_str());
        expect(last_notice().find("has not turned it on") != std::string::npos, "told that the box is not ticked");
    }
    std::printf("5. a friend with an older mod never answers\n");
    {
        World w(Host, "Old", true);
        w.run(4000);
        expect(g_notices.empty(), "nothing told in the first seconds");
        w.run(3000);
        std::printf("   on screen: %s\n", last_notice().c_str());
        expect(last_notice().find("has not turned it on") == std::string::npos && !g_notices.empty(),
               "told, but not that the box is missing (their launcher has none)");
        expect(g_notices.size() == 1, "once");
        expect(net::story_role() == net::StoryRole::Off, "not shared");
    }
    std::printf("6. a slow link full of enemy messages: a quest step, a boss's death and an item still go out\n");
    {
        World w(Host, "Friend", true);
        w.run(200);
        w.they_send(RelKind::Share, {3});
        w.run(200);
        w.cut = true;  // no acknowledgement comes back
        g_enemy_endless = 900;
        for (int i = 0; i < 5; ++i) w.now += 20, w.our_update();
        g_story_out.push_back({1}), g_boss_out.push_back({2}), g_item_out.push_back({3}), g_pair_out.push_back({4});
        for (int i = 0; i < 20; ++i) w.now += 20, w.our_update();
        expect(g_story_out.empty() && g_boss_out.empty() && g_item_out.empty() && g_pair_out.empty(),
               "all four are in the channel");
        std::printf("   (%zu fragments waiting)\n", w.us.reliable_pending());
    }
    std::printf("7. the channel was full for a while (they were loading): later gear changes still arrive\n");
    {
        World w(Host, "Friend", false);
        w.run(200);
        w.cut = true;
        for (int i = 0; i < 2300; ++i) g_sink(proto::GameEvent{proto::EventKind::Equip, Bytes(15, 4)});
        w.now += 20;
        w.link->update(w.pos, {}, w.now);  // the queue takes 2048 + 128 of them
        w.cut = false;
        w.run(4000);
        g_sink(proto::GameEvent{proto::EventKind::Equip, Bytes(15, 9)});
        w.run(500);
        uint32_t next = 0;
        bool gap = false;
        size_t n = 0;
        for (auto& m : w.got) {
            if (m.kind != RelKind::Equip) continue;
            uint32_t seq = 0;
            std::memcpy(&seq, m.bytes.data(), 4);
            gap |= seq != next;
            next = seq + 1, ++n;
        }
        expect(n > 2000 && w.got.back().bytes.back() == 9, "the last gear change reached them");
        expect(!gap, "and nothing is missing in front of it (they would wait for it forever)");
    }
    // enemy_relay.cpp keeps the enemies that wait for our world, with their last health and their death: it must
    // hear everything at once and in the order it was sent, also while we load.
    std::printf("8. guest: enemies come, are hurt, die and go while our world loads\n");
    {
        World w(Guest, "Host", false);
        w.pos.reset();
        w.now += 5000;
        w.run(200);
        g_calls.clear();
        w.they_send(RelKind::EnemySpawn, {1, 0, 0, 0, 9, 9, 9, 9});
        w.they_send(RelKind::EnemyTwin, {1, 0, 0, 0, 7, 7, 7, 7, 7, 7, 7, 7});
        w.they_send(RelKind::EnemySpawn, {2, 0, 0, 0, 9, 9, 9, 9});
        w.they_send(RelKind::EnemyState, {0x99, 0x09, 1, 0, 0, 0, 0x8F});
        w.they_send(RelKind::EnemyState, {0x68, 0x0A, 1, 0, 0, 0, 0xDD});
        w.they_send(RelKind::EnemyRemove, {2, 0, 0, 0});
        w.run(200);
        expect(at("enemy_spawn 0100000009090909") == 0 && at("enemy_twin 0100000007070707") == 1 &&
                   at("enemy_spawn 0200000009090909") == 2 && at("enemy_state 9909010000008F") == 3 &&
                   at("enemy_state 680A01000000DD") == 4 && at("enemy_remove 02000000") == 5 && g_calls.size() == 6,
               "all of it at once, in order");
        g_calls.clear();
        w.pos = proto::Vec3{1000, 0, 1000};
        w.run(100);
        expect(starting("enemy_") == 0, "nothing a second time once we are in the world");
    }
    std::printf("9. the friend's backup failed\n");
    {
        World w(Host, "Friend", true);
        w.run(200);
        w.they_send(RelKind::Share, {5});
        w.run(8000);
        std::printf("   on screen: %s\n", last_notice().c_str());
        expect(last_notice().find("could not be backed up") != std::string::npos, "told that their backup failed");
        expect(net::story_role() == net::StoryRole::Off, "not shared");
    }
    std::printf("10. our backup failed: they hear it\n");
    {
        g_backup = SaveBackupState::Failed;
        World w(Host, "Friend", true);
        w.run(200);
        Bytes last;
        for (auto& m : w.got) if (m.kind == RelKind::Share) last = m.bytes;
        expect(last == Bytes{5}, "our answer says so (" + hex(last) + ")");
        std::printf("   on screen: %s\n", last_notice().c_str());
    }
    std::printf("11. the end of the link object: role off\n");
    {
        g_backup = SaveBackupState::Done;
        World w(Host, "Friend", true);
        w.run(200);
        w.they_send(RelKind::Share, {3});
        w.run(200);
        expect(net::story_role() == net::StoryRole::Host, "sharing before");
        g_calls.clear();
        w.link.reset();
        expect(net::story_role() == net::StoryRole::Off, "off after");
        expect(count("story_reset as Off") == 1 && count("boss_reset as Off") == 1, "quests and bosses reset once");
    }
    std::printf("12. ten minutes of sharing: told once, nothing reset, the friend hears our yes again now and then\n");
    {
        World w(Host, "Friend", true);
        w.now = 0xFFFFFFFFu - 60000;  // the clock wraps around after a minute
        w.run(200);
        w.they_send(RelKind::Share, {3});
        w.run(200);
        g_calls.clear();
        for (int i = 0; i < 60; ++i) w.they_send(RelKind::Share, {3}), w.run(10000);
        expect(net::story_role() == net::StoryRole::Host, "still sharing");
        expect(g_calls.empty(), "no reset, nothing else");
        size_t told = 0, yes = 0;
        for (auto& t : g_notices) told += t.find("you now share") != std::string::npos;
        for (auto& m : w.got) yes += m.kind == RelKind::Share && m.bytes == Bytes{3};
        expect(told == 1, "told once (" + std::to_string(g_notices.size()) + " notices in all)");
        expect(yes >= 59 && yes <= 62, "our yes " + std::to_string(yes) + " times");
        g_calls.clear();
        w.they_send(RelKind::Share, {3, 3});
        w.they_send(RelKind::Boss, {0xBB});
        w.run(100);
        expect(net::story_role() == net::StoryRole::Off && count("story_reset as Off") == 1 && count("boss_reset as Off") == 1,
               "a malformed answer: off, reset once");
        expect(count("boss BB as Host") == 0, "and nothing of theirs is taken any more");
    }
    std::printf("13. the box is not ticked on either side: silence\n");
    {
        World w(Guest, "Friend", false);
        w.run(200);
        w.they_send(RelKind::Share, {0});
        w.they_send(RelKind::Story, {0x55});
        w.they_send(RelKind::Boss, {0x56});
        w.run(60000);
        size_t answers = 0;
        for (auto& m : w.got) answers += m.kind == RelKind::Share;
        expect(answers == 1 && g_notices.empty() && g_calls.empty() && net::story_role() == net::StoryRole::Off,
               "one answer, no notice, nothing taken");
    }
    std::printf("14. a friend with another mod version: both are told why, nobody connects, and once one of them updates it works\n");
    {
        std::vector<Bytes> to_host, to_guest;
        bool differ = true;  // each reads the other's datagrams as those of another version
        ClientSession host("Host", 1, [&](const Bytes& b) { to_guest.push_back(b); }, {}, Host);
        ClientSession guest("Friend", 1, [&](const Bytes& b) { to_host.push_back(b); }, {}, Guest);
        uint32_t now = 100000;
        size_t asked = 0, answered = 0;
        const auto run = [&](uint32_t ms) {
            const auto deliver = [&](std::vector<Bytes>& wire, ClientSession& to, size_t& n) {
                for (Bytes& b : std::exchange(wire, {})) {
                    ++n;
                    if (differ) b[4] = proto::kVersion - 1;
                    to.on_datagram(b, now);
                }
            };
            for (uint32_t t = 0; t < ms; t += 20) {
                now += 20;
                host.tick(now), guest.tick(now);
                deliver(to_host, host, asked), deliver(to_guest, guest, answered);
            }
        };
        const auto out = [](const ClientSession& s) {
            return s.state() == ClientSession::State::Connecting && s.peer_problem().find("both need the same mod version") != std::string::npos;
        };
        run(1000);
        expect(out(host), "the host reads: " + host.peer_problem());
        expect(out(guest), "the guest reads: " + guest.peer_problem());
        run(60000);
        expect(out(host) && out(guest) && asked >= 2 && asked <= 4, "a minute later still, asked again now and then (" + std::to_string(asked) + " times)");
        asked = answered = 0;
        for (int i = 0; i < 100; ++i) to_host.push_back(proto::encode({.body = proto::Hello{"Friend", 1, 5}}));
        run(20);
        expect(out(host) && answered == 1, "a flood of greetings gets one answer (" + std::to_string(answered) + ")");
        differ = false;
        run(35000);
        expect(host.state() == ClientSession::State::Connected && guest.state() == ClientSession::State::Connected &&
                   host.peer_problem().empty() && guest.peer_problem().empty(),
               "one of them updated: connected by itself, and nothing more is said");
        Bytes other = proto::encode({.body = proto::Hello{"Somebody", 1, 6}});
        other[4] = proto::kVersion - 1;
        host.on_datagram(other, now);
        run(1000);
        expect(host.state() == ClientSession::State::Connected && host.peer_name() == "Friend", "another version's greeting never takes over");
        guest.disconnect(now);
        run(3000);
        expect(guest.state() == ClientSession::State::Connected, "and after a lost link they find each other again");
    }
    std::printf("15. a bad link, restarts, other friends, loading screens, backups that end late or fail\n");
    {
        g_run = true;
        const uint32_t runs = argc > 2 ? static_cast<uint32_t>(std::atoi(argv[2])) : 200;
        for (uint32_t run = 0; run < runs; ++run) {
            const int before = g_run_failed;
            bad_link(run);
            if (g_run_failed != before && before < 20) std::printf("   (run %u)\n", run);
        }
        g_run = false;
        expect(g_run_failed == 0 && g_run_steps > 10000, std::to_string(runs) + " runs of 100 s, " + std::to_string(g_run_steps) + " messages");
    }
    std::printf("16. host: the guest's game is back before our timeout, while we lie dead and a contest is on\n");
    {
        g_life = {}, g_kills = {40, 0};
        World w(Host, "Friend", false);
        w.run(200);
        const auto kills_told = [&] {
            std::vector<uint32_t> n;
            for (auto& m : w.got) {
                if (m.kind != RelKind::Game) continue;
                if (const auto g = minigames::decode(m.bytes); g && g->type == minigames::Type::Kill) n.push_back(g->n);
            }
            return n;
        };
        const auto downs = [&] {
            int n = 0;
            for (auto& m : w.got) n += m.kind == RelKind::Revive && m.bytes == Bytes{0, 1, 0, 0, 0};
            return n;
        };
        expect(kills_told().empty(), "kills made alone are not told");
        g_kills.ours += 2;
        w.run(200);
        expect(kills_told() == std::vector<uint32_t>{2}, "two kills are told as two");
        ++g_life.deaths;
        w.run(200);
        expect(downs() == 1, "they hear that we are down");
        w.they_send(RelKind::Game, minigames::encode({minigames::Type::HuntStart, 0, 5, 300, 0.0f}));
        w.run(200);
        ++g_kills.ours;
        w.run(200);
        w.restart_them();
        w.to_us.clear(), w.to_them.clear();
        w.now += 4000;  // their game starts again
        w.run(1000);
        expect(w.us.epoch() == 2 && downs() == 1, "their new game hears it too");
        g_chat.clear();
        ++g_kills.ours;
        w.run(200);
        expect(kills_told() == std::vector<uint32_t>{1}, "and only the new kill");
        for (auto& t : g_chat) expect(t.find("Kill! You") == std::string::npos, "the contest is over: " + t);
        g_life = {}, g_kills = {};
    }
    std::printf("17. guest: the host goes to another area and comes back, then we do\n");
    {
        g_backup = SaveBackupState::Done;
        g_area = 100;
        World w(Guest, "Host", true);
        g_chat.clear();
        proto::PlayerState at_host;
        const auto live = [&](uint32_t ms, float x) {
            at_host.pos = {x, 0, 1000};
            for (uint32_t t = 0; t < ms; t += 100) w.them->send_local_state(at_host, w.now), w.run(100);
        };
        const auto place = [&](uint32_t area, bool scene = false) {
            w.they_send(RelKind::Loading, PlayerPlace::encode({area, scene}));
        };
        const auto told = [&] {
            std::vector<uint32_t> areas;
            for (auto& m : w.got) {
                if (m.kind != RelKind::Loading) continue;
                if (const auto p = PlayerPlace::decode(m.bytes)) areas.push_back(p->area);
            }
            return areas;
        };
        const auto everything = [&] {
            w.they_send(RelKind::EnemySpawn, {1, 0, 0, 0, 9, 9, 9, 9});
            w.they_send(RelKind::Boss, {0xB1});
            w.they_send(RelKind::Pair, {0xA1});
            w.they_send(RelKind::Story, {0x51});
            w.they_send(RelKind::Item, {0x17});
        };
        proto::SpawnInfo info;
        info.generation = 1;
        info.pos = {1010, 0, 1000};
        info.user = info.body = Bytes(256, 1);
        w.run(200);
        w.they_send(RelKind::Share, {3});
        place(100);
        net::g_waits = true;  // [coop] other_characters: no action of that character yet
        w.they_send(RelKind::Spawn, proto::encode_spawn(info));
        live(500, 1010);
        expect(count("puppet_spawn") == 0, "not loaded while no action of that character is known");
        net::g_waits = false;
        live(500, 1010);
        expect(told() == std::vector<uint32_t>{100}, "they hear our area once");
        expect(count("puppet_spawn") == 1 && g_linked && g_zone_linked && !g_marks_hidden && g_chat.empty(), "together: all on, nothing told");

        place(100, true);
        live(5000, 1010);
        expect(g_chat == std::vector<std::string>{"Host is watching a scene"}, "a scene: told once");
        expect(net::puppet_spawned() && g_linked && g_zone_linked && count("enemy_reset") == 0, "and nothing is switched off");
        place(100);
        live(500, 1010);

        g_calls.clear(), g_chat.clear();
        place(PlayerPlace::kOnTheWay);
        everything();
        live(500, 50);
        place(7);
        everything();
        live(20000, 50);
        expect(g_chat == std::vector<std::string>{"Host is in another area"}, "told once");
        expect(!net::puppet_spawned() && g_marks_hidden && !g_linked && !g_zone_linked, "no figure, no marks, no enemies, no zone");
        expect(count("enemy_reset") == 1 && count("pairs_reset") == 1 && count("boss_reset as Guest") > 0 && count("items_reset") == 0 &&
                   starting("story_reset") == 0, "what was shared went once; quests and items stay");
        expect(starting("enemy_spawn") + starting("pair A1") == 0, "nothing of that area comes in");
        expect(count("story 51 as Guest") == 2 && count("item 17") == 2 && count("boss B1 as Guest") == 2,
               "quest steps, items and how their boss fight ended do");

        g_calls.clear();
        place(PlayerPlace::kOnTheWay);
        live(5000, 60);
        expect(!net::puppet_spawned() && g_calls.size() == count("boss_reset as Guest"), "on the way back: still nothing");
        place(100);
        everything();
        live(3000, 1234);
        expect(net::puppet_spawned() && g_spawn_x == 1234 && !g_marks_hidden && g_linked && g_zone_linked, "back: all on, where they stand now");
        expect(count("puppet_spawn") == 1 && g_new_characters == 1,
               "a reload of the character we have keeps what we know of their horse; only a new one forgets it");
        expect(count("enemy_reset") == 1 && at("enemy_reset") < at("enemy_spawn 0100000009090909") && count("boss B1 as Guest") == 1 &&
                   count("pair A1") == 1, "and theirs come in after the fresh start");

        const auto bosses = [&] {
            return std::count_if(w.got.begin(), w.got.end(), [](const auto& m) { return m.kind == RelKind::Boss; });
        };
        g_scene = g_own_fight = true;  // we beat the boss first: its scene, and we are taken out at the end of it
        live(3000, 1234);
        g_scene = false;
        live(100, 1234);
        g_calls.clear(), g_chat.clear();
        g_area = 7;  // named first, the loading screen a moment later
        live(200, 1234);
        expect((told() == std::vector<uint32_t>{100, 100, 100, PlayerPlace::kOnTheWay}) && !net::puppet_spawned(), "we leave: told at once");
        g_loading = true;
        g_boss_out.push_back({0xFA});  // only now our game says that it fell
        live(500, 1234);
        expect(bosses() == 1 && count("boss_reset as Guest") == 0, "a fight of our own goes on: they hear that it fell");
        g_own_fight = false;
        g_boss_out.push_back({0xFB});
        live(9500, 1234);
        expect(bosses() == 1 && count("boss_reset as Guest") > 0, "and nothing more once it is over");
        g_loading = false;
        live(1000, 1234);
        expect(told().back() == 7, "and where we are once we are there");
        g_area = 0x42C80000;
        live(4000, 1234);
        expect(told().back() == 0 && net::puppet_spawned() && g_linked, "an area we cannot read switches nothing off");
        g_area = 7;
        live(4000, 1234);
        expect(!net::puppet_spawned() && g_marks_hidden, "apart again");
        w.restart_them();
        w.to_us.clear(), w.to_them.clear();
        w.now += 4000;
        w.run(1000);
        expect(!g_marks_hidden && g_linked && g_zone_linked && told() == std::vector<uint32_t>{7}, "a new link starts from nothing known, and hears our area");
        g_area = 0;
    }
    std::printf("18. we die: load a save from the death screen, then are revived by the friend\n");
    {
        World w(Host, "Friend", false);
        w.run(200);
        const auto heard = [&](revive::Type what) {
            return std::count_if(w.got.begin(), w.got.end(), [&](const auto& m) {
                return m.kind == RelKind::Revive && revive::decode(m.bytes)->type == what;
            });
        };
        ++g_life.deaths;
        w.run(3000);
        expect(heard(revive::Type::Down) == 1, "they hear that we are down");
        ++g_life.self_revives;  // the loading screen of the save; no ReviveAck comes
        g_loading = true;
        w.run(5000);
        expect(heard(revive::Type::Up) == 0, "not up while it loads");
        g_loading = false;
        w.run(1000);
        expect(heard(revive::Type::Up) == 1, "in the world again: they hear that we are up");
        g_chat.clear();
        w.they_send(RelKind::Revive, revive::encode({revive::Type::Down, 1}));
        w.run(1000);
        expect(g_prompt && g_prompt->name == "Friend" && !g_prompt->in_reach, "and we see it when they go down");
        g_menu = true, g_prompt.reset();
        w.run(200);
        expect(!g_prompt, "but not over a menu of ours");
        g_menu = false;
        w.run(200);
        expect(g_prompt.has_value(), "and again once it is closed");
        w.they_send(RelKind::Revive, revive::encode({revive::Type::Up, 1}));
        w.run(200);
        expect(!g_prompt, "until they are up");
        ++g_life.deaths;
        g_death = {true, true, true, revive::Screen::Offered};
        w.run(3000);
        g_death = {true};
        w.run(500);
        expect(heard(revive::Type::Down) == 2 && heard(revive::Type::Up) == 1, "our game shows us alive for a moment: not up yet");
        w.run(1000);
        expect(heard(revive::Type::Up) == 2, "for a second: up, though no ReviveAck came");
        w.restart_them();
        w.to_us.clear(), w.to_them.clear();
        w.now += 4000;
        w.run(1000);
        expect(heard(revive::Type::Down) == 0, "a new link does not hear that we are down");

        g_acts.clear();
        ++g_life.deaths;
        g_death = {true, true, true, revive::Screen::Offered};
        w.run(3000);
        g_chat.clear();
        const auto they_revive = [&] {
            w.they_send(RelKind::Revive, revive::encode({revive::Type::Revive, 3}));
            w.run(200);
        };
        g_requests = 0;
        they_revive();
        expect(g_requests == 0, "our player is not known: nothing is asked for");
        g_own = 0xA0100001;
        they_revive();
        expect(g_requests == 1, "our game does not take the request");
        g_takes = true;
        they_revive();
        they_revive();
        expect(g_requests == 2, "their next try counts, one at a time");
        expect(g_request == Bytes{0xE6, 0x09, 0, 8, 0, 1, 0, 0x10, 0xA0, 0, 1, 0, 1}, "for our player, here, free");
        w.run(5000);
        they_revive();
        expect(g_request.back() == 0, "a second one in the form that is known to work");
        expect(g_requests == 3 && g_chat.empty(), "and again when nothing came of it; nobody was revived so far");
        w.run(5000);
        they_revive();
        expect(g_requests == 4 && g_request.back() == 1, "and then free again: the two forms take turns");
        ++g_life.revives;
        g_death = {true, false, true};  // up, and the game left its death scene on
        w.run(200);
        expect(g_chat == std::vector<std::string>{"Friend revived you!"} && heard(revive::Type::Up) == 1, "up: told on both sides");

        using Act = revive::Rescue::Act;
        w.run(3000);
        expect(g_acts == std::vector<Act>{Act::EndScene, Act::EndScene, Act::CloseScreen}, "the death scene is cleaned up after a revive");
        g_death.over = false;
        w.run(3000);

        g_acts.clear(), g_chat.clear(), g_requests = 0;
        w.they_send(RelKind::Revive, revive::encode({revive::Type::Down, 2}));
        w.run(200);
        g_prompt.reset();
        ++g_life.deaths;
        g_death = {true, true, false, revive::Screen::None};
        w.run(3000);
        expect(!g_prompt && g_chat.size() == 1 && g_chat[0].starts_with("You are both down"), "both down: no way to walk, told once what to do");
        const auto alone = [&](uint32_t ms) {  // the friend is gone
            for (uint32_t t = 0; t < ms; t += 20) w.now += 20, w.to_us.clear(), w.to_them.clear(), w.our_update();
        };
        alone(9000);
        expect(g_acts == std::vector<Act>{Act::Respawn}, "no death screen: the game's own respawn is asked for, also without the friend");
        alone(11000);
        expect(g_requests == 1, "and when that brings nothing, we get up where we are");
        ++g_life.revives;
        g_death = {true};
        alone(20000);
        expect(g_requests == 1 && std::count(g_acts.begin(), g_acts.end(), Act::Respawn) == 1, "once");
        g_acts.clear();
        ++g_life.deaths;
        g_death = {};  // the loading of our own respawn: we cannot be read, and no message says that it loads
        ++g_life.self_revives;
        alone(40000);
        expect(g_acts.empty() && g_requests == 1, "our own respawn is under way: no second one into it");
        g_life = {}, g_own = 0, g_takes = false, g_death = {}, g_acts.clear();
    }
    std::printf("19. a duel nobody ends: off after 5 minutes, or when one of us is in another area\n");
    {
        g_area = 100;
        World w(Guest, "Host", false);
        w.run(200);
        const auto duel = [&](uint32_t seq) {
            w.they_send(RelKind::Game, minigames::encode({minigames::Type::DuelStart, 0, seq, 0, 0.0f}));
        };
        const auto place = [&](uint32_t area) { w.they_send(RelKind::Loading, PlayerPlace::encode({area, false})); };
        place(100);
        g_hp = 300000;
        duel(7);
        w.run(4000);
        expect(g_duel, "the fight is on");
        g_hp = 200000;
        w.run(200);
        w.run(280000, 100);
        expect(g_duel, "and goes on");
        w.run(20000, 100);
        expect(!g_duel && g_hp == 300000 && g_chat.back() == "The duel is off: nobody won in 5 minutes", "off, and healed");
        duel(8);
        w.run(4000);
        g_hp = 0;  // an enemy of our own world killed us
        place(PlayerPlace::kOnTheWay);
        place(100);  // back in the same moment
        w.run(200);
        expect(!g_duel && g_hp == 0 && g_chat.back() == "Host is in another area: the duel is off", "they went away: off, and no health for a corpse");
        place(7);
        duel(9);
        w.run(4000);
        expect(!g_duel, "none begins while we are apart");
        g_area = 0;
    }
    std::printf("20. a log mark: theirs shows here, ours reaches them with the next number\n");
    {
        World w(Guest, "Host", false);
        w.run(200);
        g_chat.clear();
        w.they_send(RelKind::Chat, log_mark::encode({4, 3600000}));
        w.run(200);
        expect(g_chat == std::vector<std::string>{"Host made mark 4"}, "theirs: told on screen");
        g_chat.clear();
        w.link->make_mark(w.now);
        w.run(200);
        std::vector<uint32_t> numbers;
        for (auto& m : w.got) {
            if (m.kind != RelKind::Chat) continue;
            if (const auto mark = log_mark::decode(m.bytes)) numbers.push_back(mark->number);
        }
        expect(numbers == std::vector<uint32_t>{5}, "ours reaches them, numbered after theirs");
        expect(g_chat == std::vector<std::string>{"Mark 5 written, sent to Host"}, "and is confirmed on screen");
    }
    std::printf("21. after our loading screen their character waits a moment: a removal held by the load goes in first\n");
    {
        World w(Host, "Friend", false);
        w.run(200);
        proto::SpawnInfo info;
        info.pos = {1010, 0, 1000}, info.user = info.body = Bytes(256, 1);
        g_loading = true;
        w.they_send(RelKind::Spawn, proto::encode_spawn(info));
        w.run(3000);
        expect(count("puppet_spawn") == 0, "not while it loads");
        g_loading = false;
        w.run(1400);
        expect(count("puppet_spawn") == 0, "nor right after");
        w.run(200);
        expect(count("puppet_spawn") == 1, "but a moment later");
    }
    std::printf("22. bow aim: ours goes out with the yaw within pi, theirs is taken only whole, finite and in range\n");
    {
        World w(Host, "Friend", false);
        std::vector<Bytes> heard;
        w.them->set_game_handlers(
            [&](const proto::GameEvent& ev, uint32_t) {
                if (ev.kind == proto::EventKind::Aim) heard.push_back(ev.payload);
            },
            {});
        w.run(1000);
        expect(heard.empty(), "nothing before the game was read");
        g_aim = net::AimAngles{4.0f, 0.25f};
        w.run(1000);
        float a[2] = {};
        if (!heard.empty() && heard.back().size() == sizeof a) std::memcpy(a, heard.back().data(), sizeof a);
        expect(std::fabs(a[0] - (4.0f - 6.2831853f)) < 1e-4f && a[1] == 0.25f, "just past pi: the same direction within it");
        expect(heard.size() >= 3 && heard.size() <= 5, "unchanged: four a second (" + std::to_string(heard.size()) + ")");
        heard.clear();
        for (int i = 0; i < 50; ++i) g_aim->yaw = 0.1f * (i % 2), w.run(20);
        expect(heard.size() >= 15 && heard.size() <= 21, "moving: at most twenty a second (" + std::to_string(heard.size()) + ")");
        g_aim.reset();
        const auto they_aim = [&](float yaw, float pitch, size_t size = 8) {
            const float v[3] = {yaw, pitch, 0};
            proto::GameEvent ev{proto::EventKind::Aim, Bytes(size)};
            std::memcpy(ev.payload.data(), v, size);
            w.them->send_event(std::move(ev), w.now);
        };
        g_calls.clear();
        they_aim(-3.0f, 0.5f);
        they_aim(1.0f, 0.0f, 7);
        they_aim(1.0f, 0.0f, 12);
        they_aim(NAN, 0.0f);
        they_aim(0.0f, INFINITY);
        they_aim(3.2f, 0.0f);
        they_aim(0.0f, -1.6f);
        w.run(200);
        expect(g_calls == std::vector<std::string>{"aim -3.00 0.50"}, "only the good one reaches their copy");
    }
    std::printf("junk from the other player\n");
    junk_from_them(Host);
    junk_from_them(Guest);
    std::printf(g_failed ? "%d FAILED\n" : "all passed\n", g_failed);
    return g_failed != 0;
}
