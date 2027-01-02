#include "mod/net/coop.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <numbers>
#include <vector>

#include "common/clock.h"
#include "common/copy_retry.h"
#include "common/bag_dock.h"
#include "common/equip_state.h"
#include "common/fx_state.h"
#include "common/quick_chat.h"
#include "common/subtitle.h"
#include "common/voice_line.h"
#include "mod/game/actor_lookup.h"
#include "mod/render/hud.h"
#include "mod/game/offsets.h"
#include "mod/input/pad.h"
#include "mod/log.h"
#include "mod/save_backup_task.h"
#include "mod/net/boss_share.h"
#include "mod/net/enemy_relay.h"
#include "mod/net/fx_relay.h"
#include "mod/net/item_gift.h"
#include "mod/net/loot_twin.h"
#include "mod/net/menu_pause.h"
#include "mod/net/voice_chat.h"
#include "mod/net/guest_hits.h"
#include "mod/net/local_capture.h"
#include "mod/net/native_suppress.h"
#include "mod/net/pair_share.h"
#include "mod/net/player_hits.h"
#include "mod/net/puppet_minimap.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/share_state.h"
#include "mod/net/story_share.h"
#include "mod/net/subtitle_share.h"
#include "mod/net/time_sync.h"
#include "mod/net/troc_sniffer.h"
#include "mod/net/weather_sync.h"

namespace cdmp::net {


namespace {

std::atomic<bool> g_ready{GetEnvironmentVariableW(L"CRIMSON_TOGETHER_TEST_HOST", nullptr, 0) > 0};  // a test host has no game to hook
constexpr size_t kMaxOutbox = 4096;            // ~1 s of events; more means the link is stuck
constexpr uint32_t kRespawnAfterRemoveMs = 1500;  // let the old copy fade out first
constexpr uint32_t kInWorldGraceMs = 500;        // a missing position read shorter than this is ignored
constexpr size_t kMaxReliableBacklog = 512;      // fragments (~560 KB) before enemy messages wait
// Quest, boss, rider and item messages are few and small: room of their own, or enemy copies on a
// slow link keep them out for as long as the fight lasts.
constexpr size_t kMaxSharedBacklog = kMaxReliableBacklog + 128;
constexpr uint32_t kRemoteSilenceMs = 8000;       // other player gone or loading
// A load often captures two template sets within ~100 ms; announce only the
// one that stays.
constexpr uint32_t kAnnounceSettleMs = 1500;
// Our game names the next area first, its loading screen may begin a moment later: not there yet.
constexpr uint32_t kArrivedMs = 3000;
constexpr uint32_t kPlaceEveryMs = 1000;  // scenes and areas are told at most this often, but for leaving one

// Applies an OtherEquipItemAck payload (04 | key | serial | n x {item, slot})
// on top of the gear a SpawnInfo carries, so a later (re)load shows it. The
// summary keeps the removals a freshly loaded copy needs (equip_state.h).
void merge_equip(proto::SpawnInfo& info, const std::vector<uint8_t>& change) {
    if (!EquipState::plausible(change.data(), change.size())) return;
    EquipState state;
    if (!info.equip.empty()) state.apply(info.equip);
    state.apply(change);
    info.equip = state.snapshot(info.player_key);
}

bool relay_is_reliable(const proto::GameEvent& ev) {
    if (ev.payload.size() < 2) return false;
    uint16_t op = 0;
    std::memcpy(&op, ev.payload.data(), 2);
    for (const auto& r : game::build_4090::kRelayedAcks) {
        if (r.op == op && r.reliable) return true;
    }
    return bag::is_op(op) || fx::must_arrive(op);
}

// The role first: what a reader on another thread still adds under the old one goes with the reset
// (share_state.h).
void set_story_role(StoryRole role) {
    if (role == g_story_role.exchange(role)) return;
    log::info("Co-op: quests and boss fights are {} shared", role != StoryRole::Off ? "now" : "no longer");
    if (role == StoryRole::Off) {
        story_reset();
        boss_reset();
    }
}

}  // namespace

void coop_set_ready() { g_ready = true; }

CoopLink::CoopLink(ClientSession& session, uint32_t delay_ms, float offset_m, bool map_pin)
    : session_(session),
      delay_ms_(delay_ms),
      delay_cap_(delay_ms),
      delay_(delay_ms, delay_ms),
      offset_m_(offset_m),
      map_pin_(map_pin) {
    puppet_set_offset(offset_m_);
    session_.set_game_handlers(
        [this](const proto::GameEvent& ev, uint32_t now) { on_event(ev, now); },
        [this](const ReliableChannel::Message& m, uint32_t now) { on_reliable(m, now); });
    // Full outbox (the network loop stalls a few seconds while our world
    // loads: a player 11-29 dropped 9529 in one burst, a player 11-28 15831):
    // movement and actions that old are worthless, but equipment and the
    // reliable relay messages must arrive, so those get room of their own.
    capture_set_sink([this](const proto::GameEvent& ev) {
        const bool must_arrive = ev.kind == proto::EventKind::Equip ||
                                 (ev.kind == proto::EventKind::Relay && relay_is_reliable(ev));
        std::lock_guard lock(outbox_mutex_);
        if (outbox_.size() >= (must_arrive ? 2 * kMaxOutbox : kMaxOutbox)) {
            ++outbox_dropped_;
            if (must_arrive) ++outbox_dropped_reliable_;
            return;
        }
        outbox_.push_back(ev);
    });
    log::info("Co-op: enabled (playout delay up to {} ms)", delay_ms_);
}

CoopLink::~CoopLink() {
    set_story_role(StoryRole::Off);
    suppress_stop(/*restore=*/true);
    capture_set_sink({});
    session_.set_game_handlers({}, {});
    if (pin_owner_) puppet_map_pin(pin_owner_, std::nullopt);
    puppet_remove();
}

// Another connection, or none. Before every message as well as every update: one receive loop can
// bring a reconnection and the first messages behind it.
void CoopLink::sync_partner(uint32_t now_ms) {
    const uint32_t epoch = session_.state() == ClientSession::State::Connected ? session_.epoch() : 0;
    if (epoch == epoch_) return;
    if (epoch_) {
        if (epoch) {
            log::info("Co-op: other side changed from '{}' to '{}'", partner_, session_.peer_name());
        } else {
            log::info("Co-op: link lost; removing the other player");
        }
        forget_partner(now_ms);
    }
    epoch_ = epoch;
    partner_ = session_.peer_name();
    share_.on_link(now_ms);
    if (!epoch) return;
    // Someone else is on the other side now (joined, replaced, or restarted
    // their game): introduce ourselves.
    log::info("Co-op: connected to '{}'", partner_);
    // Before anything of the other player's reaches our game.
    if (save_backup_ || share_.mine) save_backup_start_once(share_.mine);
    loading_sent_ = false;      // a loading screen right now is announced again
    announced_generation_ = 0;  // a (new) partner needs our spawn data
    ordered_out_ = 0;           // the new partner's channel starts from scratch
    fx_new_partner();
    // Our own copy through cdmp_peer stands where we stand and keeps
    // pushing us (it has collision): walk it beside us instead.
    const bool echo = partner_.rfind("cdmp_peer", 0) == 0;
    puppet_set_offset(echo && offset_m_ == 0.0f ? kEchoOffset : offset_m_);
    // We lie dead already: they can still revive us.
    if (revive_on_ && revive_dead_.dead) {
        session_.send_reliable(proto::RelKind::Revive, revive::encode({revive::Type::Down, revive_dead_.seq}), now_ms);
    }
}

void CoopLink::update(const std::optional<proto::Vec3>& local_pos, const proto::Quat& local_rot,
                      uint32_t now_ms) {
    sync_partner(now_ms);
    const bool connected = session_.state() == ClientSession::State::Connected;
    // Debounced: the position read fails for 50-120 ms now and then
    // (pendiente-robustez.md: 117 flickers in the logs).
    if (local_pos) local_seen_ms_ = now_ms ? now_ms : 1;
    local_in_world_ = local_pos.has_value() || (local_seen_ms_ && now_ms - local_seen_ms_ < kInWorldGraceMs);
    capture_note_in_world(local_in_world_);
    // The other player's loading screens (peer_loading.h): any datagram of
    // theirs is traffic; the session timeout follows what they told us.
    if (session_.stats().received != last_received_) {
        last_received_ = session_.stats().received;
        peer_load_.on_traffic(now_ms);
    }
    if (const uint32_t timeout = peer_load_.timeout_ms(now_ms); timeout != timeout_set_) {
        session_.set_timeout_ms(timeout);
        if (timeout_set_) {
            log::info("Co-op: session timeout {} s{}", timeout / 1000,
                      timeout > timeout_set_ ? " while the other player loads" : " again");
        }
        timeout_set_ = timeout;
    }
    delay_ms_ = delay_.update(now_ms);
    update_map_pin(connected, now_ms);
    update_quick_chat(connected, now_ms);
    update_revive(connected, now_ms);
    update_share(connected, now_ms);
    menu_pause_set_active(connected);

    // Our own events go out first: the enemy work below can take 100+ ms with
    // many copies, and everything collected before it waited that long (the
    // guest saw us ~200 ms late, lag-invitado-7oct.md); then again at the end.
    const auto send_out = [&] {
        std::vector<proto::GameEvent> out;
        {
            std::lock_guard lock(outbox_mutex_);
            out.swap(outbox_);
        }
        if (!connected || !g_ready) return;  // not linked: what was collected is dropped
        for (auto& ev : out) {
            const bool equip = ev.kind == proto::EventKind::Equip;
            if (equip || (ev.kind == proto::EventKind::Relay && relay_is_reliable(ev))) {
                // Must not get lost, and must stay in order: u32 sequence first.
                std::vector<uint8_t> b(4 + ev.payload.size());
                std::memcpy(b.data(), &ordered_out_, 4);
                std::memcpy(b.data() + 4, ev.payload.data(), ev.payload.size());
                // Counted only when it went: they would wait for a missing number forever.
                if (session_.send_reliable(equip ? proto::RelKind::Equip : proto::RelKind::Relay, b, now_ms)) {
                    ++ordered_out_;
                }
            } else {
                session_.send_event(std::move(ev), now_ms);
            }
        }
    };
    send_out();
    const auto work_from = std::chrono::steady_clock::now();
    if (connected && g_ready) tell_place(now_ms);
    // Enemy messages wait in the relay while the reliable channel is backed up
    // (a slow link with many enemies), rather than being refused by it.
    const auto send_enemies = [&] {
        while (session_.reliable_pending() < kMaxReliableBacklog) {
            auto m = enemy_take_outgoing();
            if (!m) break;
            if (!session_.send_reliable(m->first, m->second, now_ms)) {
                log::warn("Co-op: an enemy message ({} bytes) did not fit in the reliable channel", m->second.size());
            }
        }
    };
    // Then the enemies' swings and both players' blows, for the same reason: they need not wait until every
    // enemy's position is read. An enemy goes before its own actions, which the guest drops without it.
    if (connected && g_ready) {
        send_enemies();
        for (auto& ev : enemy_take_actions()) session_.send_event(std::move(ev), now_ms);
        for (auto& ev : hits_take_events()) {
            note_hit(hit_out_, ev, now_ms);
            session_.send_event(std::move(ev), now_ms);
        }
        for (auto& ev : guest_hits_take_events()) {
            note_hit(hit_out_, ev, now_ms);
            session_.send_event(std::move(ev), now_ms);
        }
    }
    enemy_set_linked(connected && g_ready && !apart_);
    update_enemy_zone(connected && g_ready && !apart_, local_pos, now_ms);
    if (!connected || !g_ready) {
        loot_tick();  // finishes what a lost link cut off
        return;
    }
    // Our loading screens, so the other side waits longer for us (peer_loading.h).
    const bool loading = sniffer_world_loading();
    if (loading != loading_sent_ &&
        session_.send_reliable(proto::RelKind::Loading, PeerLoadWatch::encode(loading), now_ms)) {
        loading_sent_ = loading;
        log::info("Co-op: told the other player our loading screen {}", loading ? "started" : "ended");
    }
    enemy_tick();
    loot_tick();
    send_enemies();  // the ones picked since: enemy_host_tick also takes the actions that came in meanwhile
    for (auto& ev : enemy_host_tick()) session_.send_event(std::move(ev), now_ms);
    if (same_world()) {
        if (auto ev = time_sync_tick(now_ms)) session_.send_event(std::move(*ev), now_ms);
        if (auto ev = weather_sync_tick(now_ms)) session_.send_event(std::move(*ev), now_ms);
        send_aim(now_ms);
    }
    const auto send_all = [&](proto::RelKind kind, auto take) {
        while (session_.reliable_pending() < kMaxSharedBacklog) {
            const auto m = take();
            if (!m) break;
            if (!session_.send_reliable(kind, *m, now_ms)) {
                log::warn("Co-op: a message of kind {} ({} bytes) did not fit in the reliable channel",
                          static_cast<int>(kind), m->size());
            }
        }
    };
    if (story_shared()) {
        story_tick(same_world(), now_ms);  // apart, the guest keeps the host's steps for later
        send_all(proto::RelKind::Story, story_take_outgoing);
        // Apart, only a fight of our own goes on: who beats the boss first is taken out of its area first, often
        // before the game says that it fell, and the other's has to end with it.
        if (!apart_ || boss_fight_here()) {
            boss_tick(local_in_world_, now_ms);
            send_all(proto::RelKind::Boss, boss_take_outgoing);
        } else {
            boss_reset();
        }
    }
    if (strict_roles_) {  // never with ourselves through cdmp_peer: our own blows would come back
        pairs_tick(same_world(), now_ms);
        send_all(proto::RelKind::Pair, pairs_take_outgoing);
    }
    items_tick(local_in_world_, now_ms);
    send_all(proto::RelKind::Item, items_take_outgoing);
    if (same_world()) {
        send_all(proto::RelKind::Subtitle, subtitles_take_outgoing);
        send_all(proto::RelKind::LineVoice, [this, now_ms] {
            auto out = voice_take_outgoing(now_ms);
            // 0.7.0 drops a line with a speaker's spot and plays nothing: another build gets it without.
            if (out && !session_.peer_problem().empty()) out = voice_line::without_spot(*out);
            return out;
        });
    }
    send_out();  // what came in meanwhile
    {
        // The enemy work's share of a loop (analisis-ia2/P3 §5), every 10 s.
        static std::vector<int64_t> spent;
        static uint32_t spent_at = 0;
        spent.push_back(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                                              work_from)
                            .count());
        if (now_ms - spent_at >= 10000) {
            spent_at = now_ms;
            std::sort(spent.begin(), spent.end());
            log::info("Timing: network loop's enemy/zone work, 10 s: {} loops | p50 {:.1f} p95 {:.1f} max {:.1f} ms",
                      spent.size(), spent[spent.size() / 2] / 1000.0, spent[spent.size() * 95 / 100] / 1000.0,
                      spent.back() / 1000.0);
            spent.clear();
        }
    }

    // Silence from the other player: hide their character until they're back.
    if (session_.stats().remote_states != last_remote_states_) {
        last_remote_states_ = session_.stats().remote_states;
        last_remote_ms_ = now_ms;
        if (const auto& rs = session_.remote_state(); rs && !apart_) puppet_note_remote_position(rs->pos);
        if (const auto& rs = session_.remote_state();
            rs && delay_.observe_position(rs->pos.x, rs->pos.y, rs->pos.z) && delay_.teleports() <= 50) {
            log::info("Co-op: the other player teleported; playout delay snaps to {} ms", delay_.target());
        }
    }
    if (puppet_spawned() && now_ms - last_remote_ms_ > kRemoteSilenceMs) {
        log::info("Co-op: nothing from the other player for {} s; removing their character",
                  kRemoteSilenceMs / 1000);
        remove_puppet(now_ms);
        remote_generation_ = 0;
        remote_silent_ = true;
    }
    if (remote_silent_ && !apart_ && now_ms - last_remote_ms_ < 1000 && last_spawn_ && !remote_spawn_) {
        remote_silent_ = false;
        remote_spawn_ = last_spawn_;
        if (const auto& rs = session_.remote_state()) remote_spawn_->pos = rs->pos;
        log::info("Co-op: the other player is back; reloading their character");
    }

    // The sender dismounted: the copy would stay stuck; reload it where they are.
    if (puppet_take_reload_request() && puppet_spawned() && last_spawn_ && !remote_spawn_) {
        // Never at the map origin (0.5.34 did it from a relative Move: a player 12-05 22:00:04,
        // their game ended 20 s later): the jump target, else their state position, else
        // no reload at all.
        auto at_origin = [](const proto::Vec3& p) { return std::fabs(p.x) < 100.0f && std::fabs(p.z) < 100.0f; };
        std::optional<proto::Vec3> to = puppet_take_reload_at();
        if (!to || at_origin(*to)) {
            to.reset();
            if (const auto& rs = session_.remote_state(); rs && !at_origin(rs->pos)) to = rs->pos;
        }
        if (to) {
            remove_puppet(now_ms);
            remote_spawn_ = last_spawn_;
            remote_spawn_->pos = *to;
        } else {
            log::info("Co-op: reload skipped: their position reads as the map origin");
        }
    }

    // Vanished copy (loading screen, area change): load it again.
    constexpr uint32_t kSpawnGraceMs = 8000, kMissingMs = 3000;
    // While the world loads our injections wait: the copy is not missing, its
    // load is held (a second load of the same keys would follow it).
    // A removal held by the load goes in well before the next load: back to back, the game refused the load.
    if (loading) spawn_not_before_ms_ = now_ms + kRespawnAfterRemoveMs;
    if (loading && puppet_spawned()) {
        spawned_at_ms_ = now_ms;
        missing_since_ms_ = 0;
    }
    if (!loading && puppet_spawned() && local_pos && now_ms - spawned_at_ms_ > kSpawnGraceMs) {
        if (puppet_position()) {
            missing_since_ms_ = 0;
            if (!copy_seen_) {
                copy_seen_ = true;
                if (copy_failures_ >= copy_retry::kNoticeAt) {
                    log::info("Co-op: the other player's character loaded after {} failed loads", copy_failures_);
                }
                if (copy_notice_) {
                    render::hud_notice(render::NoticeSlot::Character, "", false);
                    copy_notice_ = false;
                }
                copy_failures_ = 0;
            }
        } else if (!missing_since_ms_) {
            missing_since_ms_ = now_ms;
        } else if (now_ms - missing_since_ms_ > kMissingMs && last_spawn_ && !remote_spawn_) {
            log::info("Co-op: the other player's character is gone from our world (loading screen?); "
                      "loading it again");
            puppet_forget();
            remote_spawn_ = last_spawn_;
            if (const auto& rs = session_.remote_state()) remote_spawn_->pos = rs->pos;
            missing_since_ms_ = 0;
            // Never seen since this load: the game threw the load away (live logs 12-09..12-12:
            // "Actor unpackInformation failed", every 11 s for a whole session). Wait longer.
            copy_failures_ = copy_seen_ ? 0 : copy_failures_ + 1;
            if (const uint32_t wait = copy_retry::wait_ms(copy_failures_)) {
                copy_wait_until_ms_ = now_ms + wait;
                log::info("Co-op: their character never appeared in {} loads in a row (the game did not "
                          "accept it); next load in {} s",
                          copy_failures_, wait / 1000);
            }
            if (copy_failures_ == copy_retry::kNoticeAt && !copy_diag_done_ && last_spawn_) {
                copy_diag_done_ = true;
                puppet_log_key_context(*last_spawn_);
            }
            if (copy_failures_ == copy_retry::kNoticeAt && !copy_notice_) {
                copy_notice_ = true;
                render::hud_notice(render::NoticeSlot::Character,
                                   "the other player's character doesn't load in your game (often gear or DLC "
                                   "content your game doesn't have) - their marker still shows where they are; "
                                   "Crimson Together keeps trying",
                                   true);
            }
        }
    }

    // Announce ourselves (again after every new load: equipment may differ).
    const uint32_t gen = capture_template_generation();
    if (gen != seen_generation_) {
        seen_generation_ = gen;
        seen_generation_ms_ = now_ms;
    }
    // Our horse came after that (called later, live test 6 Oct: the other
    // player saw us ride on nothing): announce again, with it.
    const uint32_t horse = capture_horse_present();
    const bool horse_new = horse && horse != announced_horse_ && gen == announced_generation_;
    if (local_pos && gen != 0 && (gen != announced_generation_ || horse_new) &&
        now_ms - seen_generation_ms_ >= kAnnounceSettleMs) {
        if (auto info = capture_spawn_info(*local_pos, local_rot)) {
            const auto bytes = proto::encode_spawn(*info);
            if (session_.send_reliable(proto::RelKind::Spawn, bytes, now_ms)) {
                if (horse_new) log::info("Co-op: our horse 0x{:08X} is here now; sending our character again", horse);
                announced_generation_ = gen;
                // Never again for this horse, even if it was not in the world by now.
                announced_horse_ = horse_new ? horse : info->horse_key;
                last_spawn_sent_ = info->generation;
                announced_pet_ = 0;  // they drop it with each Spawn
                capture_resend_bag();  // and load our copy wearing the thing again ([coop] show_bag)
                log::info("Co-op: sent our character ({} bytes, spawn {})", bytes.size(),
                          info->generation);
                // 0.5.52: and our current action right behind it, so the copy never stands with none
                if (capture_resend_last_action()) log::info("Co-op: sent our current action with it");
            }
        }
    }

    // Our pet, behind our character ([coop] show_pet; never present with it off).
    if (local_pos && !loading && gen != 0 && gen == announced_generation_ && now_ms - pet_sent_ms_ >= 5000) {
        if (const uint32_t pet = capture_pet_present(); pet != announced_pet_) {
            const auto info = pet ? capture_pet_info() : std::optional<proto::PetInfo>(std::in_place);
            if (info && session_.send_reliable(proto::RelKind::Pet, proto::encode_pet(*info), now_ms)) {
                announced_pet_ = pet;
                pet_sent_ms_ = now_ms;
                log::info("Co-op: {}", pet ? "sent our pet" : "told them our pet is gone");
            }
        }
    }

    // Load the other player once we are in the world ourselves.
    if (remote_spawn_ && !apart_ && local_pos && !loading && deadline_reached(now_ms, spawn_not_before_ms_) &&
        deadline_reached(now_ms, copy_wait_until_ms_)) {
        if (puppet_spawned()) {
            remove_puppet(now_ms);  // the old character goes first, also while the new one has no action yet
            return;
        }
        if (puppet_waits_for_action(*remote_spawn_)) return;
        if (puppet_spawn(*remote_spawn_)) {
            fx_copy_loaded();
            spawned_at_ms_ = now_ms;
            missing_since_ms_ = 0;
            copy_seen_ = false;
            remote_generation_ = remote_spawn_->generation;
            log::info("Co-op: the other player is in our world (spawn {})", remote_generation_);
        }
        remote_spawn_.reset();
    }
}

namespace {
bool game_window_in_front() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}
constexpr uint32_t kPingShowMs = 60000;
}  // namespace

void CoopLink::update_quick_chat(bool connected, uint32_t now_ms) {
    if (ping_owner_ && (now_ms - ping_ms_ > kPingShowMs || !connected)) {
        puppet_ping_pin(ping_owner_, std::nullopt);
        ping_owner_ = 0;
    }
    if (!connected && race_.on) race_.on = false;
    if (!quick_chat_) return;
    update_race(now_ms);
    update_minigames(connected, now_ms);
    // Ctrl+1..4 = kMessages, Ctrl+5 = ping our spot, Ctrl+6 = race to the last ping, Ctrl+7/8/9/0 =
    // minigames.h. Edges only; only while the game is in front (GetAsyncKeyState sees keys pressed in
    // any window).
    uint32_t down = 0;
    if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) && game_window_in_front()) {
        for (int i = 0; i < 9; ++i) {
            if (GetAsyncKeyState('1' + i) & 0x8000) down |= 1u << i;
        }
        if (GetAsyncKeyState('0') & 0x8000) down |= 1u << 9;
        if (GetAsyncKeyState(VK_OEM_MINUS) & 0x8000) down |= 1u << 10;  // Ctrl+- duel
        if (GetAsyncKeyState(VK_OEM_PLUS) & 0x8000) down |= 1u << 11;   // Ctrl+= fishing contest
    }
    const uint32_t pressed = down & ~chat_keys_down_;
    chat_keys_down_ = down;
    if (!pressed || !connected || now_ms - chat_sent_ms_ < 750) return;
    if ((pressed & 0x430) && apart_) {
        render::hud_notice(render::NoticeSlot::Chat,
                           "No pings, races or duels now: " + partner_or("the other player") + " is in another area", true,
                           5000, true);
        return;
    }
    if (minigame_keys(pressed, now_ms)) {
        chat_sent_ms_ = now_ms;
        return;
    }
    quick_chat::Msg m;
    std::string mine;
    const std::string their = partner_.empty() ? std::string("their") : partner_ + "'s";
    if (pressed & 0x20) {
        if (!last_ping_ms_ || now_ms - last_ping_ms_ > 10 * 60 * 1000) {
            render::hud_notice(render::NoticeSlot::Chat, "Race: ping a spot first (Ctrl+5), then Ctrl+6", true, 5000, true);
            return;
        }
        m.kind = quick_chat::Kind::RaceStart;
        m.pos = last_ping_;
        mine = "You started a race to the pin";
    } else if (pressed & 0x10) {
        const uint32_t own = capture_own_player_key();
        const auto at = own ? game::actor_world_position(own) : std::nullopt;
        if (!at) return;
        m.kind = quick_chat::Kind::Ping;
        m.pos = *at;
        mine = "You pinged your spot on " + their + " map";
    } else {
        for (uint8_t i = 0; i < quick_chat::kMessageCount; ++i) {
            if (pressed & (1u << i)) { m.id = i; break; }
        }
        mine = std::string("You: ") + quick_chat::kMessages[m.id];
    }
    if (!session_.send_reliable(proto::RelKind::Chat, quick_chat::encode(m), now_ms)) return;
    chat_sent_ms_ = now_ms;
    if (m.kind == quick_chat::Kind::Ping) {
        last_ping_ = m.pos;
        last_ping_ms_ = now_ms;
    }
    if (m.kind == quick_chat::Kind::RaceStart) {
        race_.start(m.pos, now_ms);
        race_count_shown_ = -1;
    } else {
        render::hud_notice(render::NoticeSlot::Chat, mine, false, 6000, true);
    }
    log::info("Co-op: quick chat sent: {}", mine);
}

// ---- Minigames (minigames.h) ----------------------------------------------------------------

bool CoopLink::send_game(const minigames::Msg& m, uint32_t now_ms) {
    return session_.send_reliable(proto::RelKind::Game, minigames::encode(m), now_ms);
}

std::string CoopLink::partner_or(const char* fallback) const {
    return partner_.empty() ? std::string(fallback) : partner_;
}

// Ctrl+7..0, and Ctrl+1..3 while a rock-paper-scissors round waits for our pick. True = handled.
bool CoopLink::minigame_keys(uint32_t pressed, uint32_t now_ms) {
    using minigames::Type;
    const uint32_t seq = now_ms | 1u;
    const std::string who = partner_or("the other player");
    if (rps_.open && !rps_.mine && (pressed & 0x7)) {
        const uint8_t p = (pressed & 1) ? 1 : (pressed & 2) ? 2 : 3;
        rps_.pick(p);
        send_game({Type::RpsPick, p, rps_.seq, 0, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("You picked {}. Waiting for {}...", minigames::rps_name(p), who), false, 4000,
                           true);
        return true;
    }
    if (pressed & 0x40) {  // Ctrl+7
        rps_.start(seq, now_ms);
        send_game({Type::RpsStart, 0, seq, 0, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat, "Rock-paper-scissors! Ctrl+1 Rock, Ctrl+2 Paper, Ctrl+3 Scissors",
                           false, 6000, true);
        log::info("Co-op: game: we started rock-paper-scissors");
        return true;
    }
    if (pressed & 0x80) {  // Ctrl+8
        if (hunt_.on) {
            render::hud_notice(render::NoticeSlot::Chat, "A hunting contest is already on (Ctrl+0 calls it off)", true,
                               4000, true);
            return true;
        }
        hunt_.start(seq, now_ms, minigames::kHuntSeconds, capture_kills().ours);
        hunt_credit_ = 0;
        hunt_shown_ms_ = now_ms;
        send_game({Type::HuntStart, 0, seq, minigames::kHuntSeconds, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("Hunting contest: most kills in {} minutes wins. GO!", minigames::kHuntSeconds / 60),
                           false, 6000, true);
        log::info("Co-op: game: we started a hunting contest");
        return true;
    }
    if (pressed & 0x100) {  // Ctrl+9: we seek
        hide_.start(seq, true, now_ms);
        hide_shown_ms_ = 0;
        send_game({Type::HideStart, 0, seq, 0, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("Hide and seek: you seek. {} hides for 30 s: close your eyes!", who), false,
                           6000, true);
        log::info("Co-op: game: we started hide and seek (we seek)");
        return true;
    }
    if (pressed & 0x400) {  // Ctrl+-: duel
        if (duel_.on()) {
            render::hud_notice(render::NoticeSlot::Chat, "A duel is already on (Ctrl+0 calls it off)", true, 4000, true);
            return true;
        }
        duel_.start(seq, now_ms);
        duel_begin();
        send_game({Type::DuelStart, 0, seq, 0, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("Duel with {}! Best of 3, nobody dies. Round 1 in 3...", who), false, 4000, true);
        log::info("Co-op: game: we started a duel");
        return true;
    }
    if (pressed & 0x800) {  // Ctrl+=: fishing contest
        if (fish_.on) {
            render::hud_notice(render::NoticeSlot::Chat, "A fishing contest is already on (Ctrl+0 calls it off)", true,
                               4000, true);
            return true;
        }
        fish_.start(seq, now_ms, minigames::kFishSeconds, capture_fish().points);
        fish_shown_ms_ = now_ms;
        send_game({Type::FishStart, 0, seq, minigames::kFishSeconds, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat,
                           "Fishing contest: 6 minutes, keep your fish! River 1, sea 2, legendary 5 points. GO!", false,
                           6000, true);
        log::info("Co-op: game: we started a fishing contest");
        return true;
    }
    if (pressed & 0x200) {  // Ctrl+0
        if (duel_.on()) {
            send_game({Type::Cancel, 0, duel_.seq, 0, 0.0f}, now_ms);
            end_minigame(duel_.seq, "You called the duel off");
            return true;
        }
        const uint32_t s = hide_.on ? hide_.seq : hunt_.on ? hunt_.seq : fish_.on ? fish_.seq : 0;
        if (!s && race_.on) {  // theirs goes on
            race_.on = false;
            render::hud_notice(render::NoticeSlot::Chat, "You left the race", false, 4000, true);
        }
        if (!s) return true;
        send_game({Type::Cancel, 0, s, 0, 0.0f}, now_ms);
        end_minigame(s, "You called the game off");
        return true;
    }
    return false;
}

void CoopLink::duel_begin() {
    hits_set_duel(true);
    guest_hits_set_duel(false);  // blows count from "Fight!"
}

void CoopLink::duel_heal() {
    // Back to the round's starting HP (the generic stat path; never past max). Not once an enemy killed us.
    if (const int64_t hp = hits_own_hp(); duel_start_hp_ > 0 && hp > 0) {
        const int64_t now_hp = std::min(duel_shadow_hp_, hp);
        if (duel_start_hp_ > now_hp) hits_vary_own_hp(duel_start_hp_ - now_hp);
    }
    duel_shadow_hp_ = duel_start_hp_;
}

void CoopLink::duel_finish() {
    if (duel_.phase == minigames::Duel::Phase::Fight) duel_heal();
    duel_.phase = minigames::Duel::Phase::Off;
    guest_hits_set_duel(false);
    hits_set_duel(false);
    duel_start_hp_ = 0;
}

void CoopLink::end_minigame(uint32_t seq, const std::string& line) {
    bool ended = false;
    if (hide_.on && hide_.seq == seq) hide_.on = false, ended = true;
    if (hunt_.on && hunt_.seq == seq) hunt_.on = false, ended = true;
    if (fish_.on && fish_.seq == seq) fish_.on = false, ended = true;
    if (duel_.on() && duel_.seq == seq) duel_finish(), ended = true;
    if (!ended) return;
    puppet_marks_set_hidden(false);
    render::hud_notice(render::NoticeSlot::Chat, line, false, 6000, true);
    log::info("Co-op: game: {}", line);
}

void CoopLink::update_minigames(bool connected, uint32_t now_ms) {
    using minigames::Type;
    if (!connected) {
        rps_.open = false;
        hunt_.on = false;
        hide_.on = false;
        fish_.on = false;
        if (duel_.on()) duel_finish();
        puppet_marks_set_hidden(false);
        partner_stamina_pct_ = -1;
        kills_seeded_ = false;  // kills made alone are not told later
        stamina_sent_ = -1;
        return;
    }
    const std::string who = partner_or("The other player");
    // Stamina for their name tag.
    if (const int pct = own_stamina_pct_.load();
        pct >= 0 && minigames::stamina_worth_sending(stamina_sent_, pct, now_ms - stamina_sent_ms_)) {
        if (send_game({Type::Stamina, static_cast<uint8_t>(pct), 1, 0, 0.0f}, now_ms)) {
            stamina_sent_ = pct;
            stamina_sent_ms_ = now_ms;
        }
    }
    if (rps_.timed_out(now_ms)) {
        render::hud_notice(render::NoticeSlot::Chat, "Rock-paper-scissors: time's up, no result", true, 4000, true);
    }
    if (const auto r = rps_.result()) {
        const std::string line =
            std::format("{} vs {}: {}  (score {}-{}{})", minigames::rps_name(rps_.mine), minigames::rps_name(rps_.theirs),
                        *r > 0 ? "YOU WIN!" : *r < 0 ? who + " wins" : "a tie", rps_.wins, rps_.losses,
                        rps_.ties ? std::format(", {} ties", rps_.ties) : std::string());
        render::hud_notice(render::NoticeSlot::Chat, line, false, 8000, true);
        log::info("Co-op: game: rock-paper-scissors: {}", line);
    }
    // Hunting contest: our kills (theirs on our enemies are sent to them as theirs).
    const auto kills = capture_kills();
    // Kill feed: ours go to them; theirs made in our world we see here.
    if (!kills_seeded_) {
        kills_seeded_ = true;
        kills_ours_seen_ = kills.ours;
        kills_theirs_seen_ = kills.theirs_here;
    }
    if (kills.ours != kills_ours_seen_) {
        send_game({Type::Kill, 0, 1, kills.ours - kills_ours_seen_, 0.0f}, now_ms);
        kills_ours_seen_ = kills.ours;
    }
    if (const uint32_t n = feed_.take(now_ms); n && !hunt_.on) {
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("{} got {} ({} this session)", who, n == 1 ? std::string("a kill") : std::format("{} kills", n),
                                       feed_.total),
                           false, 3000, false);
    }
    if (kills.theirs_here != kills_theirs_seen_) {
        const uint32_t credit = kills.theirs_here - kills_theirs_seen_;
        kills_theirs_seen_ = kills.theirs_here;
        feed_.add(credit);
        if (hunt_.on && hunt_.seconds_left(now_ms) > 0) {
            send_game({Type::HuntScore, 1, hunt_.seq, credit, 0.0f}, now_ms);  // a = 1: credit for them
        }
    }
    if (hunt_.on) {
        const uint32_t ours = kills.ours + hunt_credit_;
        if (hunt_.on_kills(ours, now_ms)) {
            send_game({Type::HuntScore, 0, hunt_.seq, hunt_.mine, 0.0f}, now_ms);
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("Kill! You {} - {} {}  ({} s left)", hunt_.mine, hunt_.theirs, who,
                                           hunt_.seconds_left(now_ms)),
                               false, 4000, true);
        } else if (hunt_.seconds_left(now_ms) > 0 && now_ms - hunt_shown_ms_ >= 30000) {
            hunt_shown_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("Hunt: you {} - {} {}  ({} s left)", hunt_.mine, hunt_.theirs, who,
                                           hunt_.seconds_left(now_ms)),
                               false, 4000, true);
        }
        if (const auto r = hunt_.result(now_ms)) {
            const std::string line = std::format("Hunting contest over: you {} - {} {}. {}", hunt_.mine, hunt_.theirs,
                                                 who, *r > 0 ? "YOU WIN!" : *r < 0 ? who + " wins" : "A tie");
            render::hud_notice(render::NoticeSlot::Chat, line, false, 10000, true);
            log::info("Co-op: game: {}", line);
            hunt_credit_ = 0;
        }
    }
    update_duel(now_ms);
    // Fishing contest (a Hunt over fish points).
    if (fish_.on) {
        if (fish_.on_kills(capture_fish().points, now_ms)) {
            send_game({Type::FishScore, 0, fish_.seq, fish_.mine, 0.0f}, now_ms);
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("Fish! You {} - {} {}  ({} s left)", fish_.mine, fish_.theirs, who,
                                           fish_.seconds_left(now_ms)),
                               false, 4000, true);
        } else if (fish_.seconds_left(now_ms) > 0 && now_ms - fish_shown_ms_ >= 60000) {
            fish_shown_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("Fishing: you {} - {} {} points  ({} s left)", fish_.mine, fish_.theirs,
                                           who, fish_.seconds_left(now_ms)),
                               false, 4000, true);
        }
        if (const auto r = fish_.result(now_ms)) {
            const std::string line = std::format("Fishing contest over: you {} - {} {} points. {}", fish_.mine,
                                                 fish_.theirs, who,
                                                 *r > 0 ? "YOU WIN!" : *r < 0 ? who + " wins" : "A tie");
            render::hud_notice(render::NoticeSlot::Chat, line, false, 10000, true);
            log::info("Co-op: game: {}", line);
        }
    }
    // Hide and seek.
    puppet_marks_set_hidden(apart_ || hide_.hide_marks(now_ms));
    if (!hide_.on) return;
    const uint32_t own = capture_own_player_key();
    const auto at = own ? game::actor_world_position(own) : std::nullopt;
    float distance = -1.0f;
    if (const auto& rs = session_.remote_state(); rs && at && !apart_) {
        const float dx = at->x - rs->pos.x, dy = at->y - rs->pos.y, dz = at->z - rs->pos.z;
        distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    const auto phase = hide_.phase(now_ms);
    const uint32_t since = now_ms - hide_.start_ms;
    if (phase == minigames::HideSeek::Phase::Hiding) {
        const uint32_t left = (minigames::kHideMs - since + 999) / 1000;
        if (now_ms - hide_shown_ms_ >= 5000) {
            hide_shown_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat,
                               hide_.seeker ? std::format("{} is hiding... {} s", who, left)
                                            : std::format("HIDE! {} comes looking in {} s", who, left),
                               false, 3000, true);
        }
        return;
    }
    if (!hide_.seeking_announced) {
        hide_.seeking_announced = true;
        hide_shown_ms_ = now_ms;
        render::hud_notice(render::NoticeSlot::Chat,
                           hide_.seeker ? std::format("Go find {}! 3 minutes", who)
                                        : std::format("{} is looking for you now. Stay hidden for 3 minutes!", who),
                           false, 5000, true);
    }
    if (hide_.found(distance, now_ms)) {
        const float t = hide_.seek_seconds(now_ms);
        send_game({Type::HideFound, 0, hide_.seq, 0, t}, now_ms);
        end_minigame(hide_.seq, std::format("Found {} in {:.0f} s! YOU WIN!", who, t));
        return;
    }
    if (hide_.timed_out(now_ms)) {
        end_minigame(hide_.seq, hide_.seeker ? std::format("Time's up: {} stayed hidden and wins", who)
                                             : std::string("Time's up: you stayed hidden. YOU WIN!"));
        return;
    }
    if (hide_.seeker && distance >= 0.0f && now_ms - hide_shown_ms_ >= 20000) {
        hide_shown_ms_ = now_ms;
        const char* h = hide_.hint(distance);
        const uint32_t left = (minigames::kHideMs + minigames::kSeekMs - since) / 1000;
        render::hud_notice(render::NoticeSlot::Chat,
                           *h ? std::format("{}! ({} s left)", h, left)
                              : std::format("{:.0f} m away ({} s left)", distance, left),
                           false, 4000, true);
    }
}

void CoopLink::update_duel(uint32_t now_ms) {
    using minigames::Type;
    if (!duel_.on()) return;
    const std::string who = partner_or("The other player");
    const auto step = duel_.tick(now_ms);
    if (step == minigames::Duel::Step::Go) {
        duel_start_hp_ = hits_own_hp();
        duel_shadow_hp_ = duel_start_hp_;
        duel_seen_hp_ = duel_start_hp_;
        guest_hits_set_duel(true);
        render::hud_notice(render::NoticeSlot::Chat, std::format("Round {}: FIGHT!", duel_.round), false, 2500, true);
    } else if (step == minigames::Duel::Step::NextRound) {
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("Round {} in 3...  (you {} - {} {})", duel_.round, duel_.mine, duel_.theirs, who),
                           false, 3000, true);
    } else if (step == minigames::Duel::Step::Over) {
        const bool won = duel_.mine > duel_.theirs;
        const std::string line = std::format("Duel over: you {} - {} {}. {}", duel_.mine, duel_.theirs, who,
                                             won ? "YOU WIN!" : who + " wins");
        duel_finish();
        render::hud_notice(render::NoticeSlot::Chat, line, false, 10000, true);
        log::info("Co-op: game: {}", line);
        return;
    } else if (step == minigames::Duel::Step::TimeUp) {
        end_minigame(duel_.seq, std::format("The duel is off: nobody won in {} minutes", minigames::kDuelFightMs / 60000));
        return;
    }
    if (duel_.phase != minigames::Duel::Phase::Fight) return;
    // The server's HP when it changes (enemies, regen, our applied blows): the shadow follows it.
    if (const int64_t hp = hits_own_hp(); hp > 0 && hp != duel_seen_hp_) {
        duel_seen_hp_ = hp;
        duel_shadow_hp_ = hp;
    }
    for (const int32_t base : guest_hits_take_duel_blows()) {
        send_game({Type::DuelHit, duel_.round, duel_.seq, static_cast<uint32_t>(base), 0.0f}, now_ms);
    }
}

void CoopLink::on_duel_hit(uint8_t round, uint32_t base, uint32_t now_ms) {
    using minigames::Type;
    if (duel_.phase != minigames::Duel::Phase::Fight || round != duel_.round) return;
    const int64_t max = hits_own_hp_max();
    const int64_t dmg = minigames::duel_damage(base, max, duel_shadow_hp_);
    if (dmg > 0 && hits_vary_own_hp(-dmg)) duel_shadow_hp_ -= dmg;
    if (minigames::duel_down(max, duel_shadow_hp_)) {
        const std::string who = partner_or("The other player");
        send_game({Type::DuelLost, duel_.round, duel_.seq, 0, 0.0f}, now_ms);
        duel_heal();
        duel_.lost(duel_.round, now_ms);
        guest_hits_set_duel(false);
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("{} wins round {}  (you {} - {} {})", who, duel_.round, duel_.mine,
                                       duel_.theirs, who),
                           true, 4000, true);
        log::info("Co-op: game: duel round {} lost", duel_.round);
    }
}

void CoopLink::on_game(const std::vector<uint8_t>& bytes, uint32_t now_ms) {
    using minigames::Type;
    const auto m = minigames::decode(bytes);
    if (!m) return;
    const std::string who = partner_or("The other player");
    switch (m->type) {
        case Type::RpsStart:
            if (rps_.start(m->seq, now_ms)) {
                render::hud_notice(render::NoticeSlot::Chat,
                                   who + ": rock-paper-scissors! Ctrl+1 Rock, Ctrl+2 Paper, Ctrl+3 Scissors", false,
                                   6000, true);
            }
            return;
        case Type::RpsPick:
            rps_.their_pick(m->seq, m->a);
            if (rps_.open && rps_.seq == m->seq && !rps_.mine) {
                render::hud_notice(render::NoticeSlot::Chat, who + " has picked. Your turn: Ctrl+1/2/3", false, 4000, true);
            }
            return;
        case Type::HuntStart:
            if (hunt_.on && hunt_.seq >= m->seq) return;
            hunt_.start(m->seq, now_ms, m->n, capture_kills().ours);
            hunt_credit_ = 0;
            hunt_shown_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("{} started a hunting contest: most kills in {} minutes. GO!", who, m->n / 60),
                               false, 6000, true);
            log::info("Co-op: game: '{}' started a hunting contest", who);
            return;
        case Type::HuntScore:
            if (!hunt_.on || hunt_.seq != m->seq) return;
            if (m->a == 1) {  // our blow killed one of their enemies: our kill
                hunt_credit_ += m->n;
                return;
            }
            if (m->n > hunt_.theirs) {
                hunt_.their_score(m->seq, m->n);
                render::hud_notice(render::NoticeSlot::Chat,
                                   std::format("{} got a kill! You {} - {} {}", who, hunt_.mine, hunt_.theirs, who),
                                   false, 4000, true);
            }
            return;
        case Type::HideStart:
            hide_.start(m->seq, false, now_ms);
            hide_shown_ms_ = 0;
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("Hide and seek: {} seeks. HIDE! You have 30 s", who), false, 6000, true);
            log::info("Co-op: game: '{}' started hide and seek (we hide)", who);
            return;
        case Type::HideFound:
            if (hide_.on && hide_.seq == m->seq && !hide_.seeker) {
                end_minigame(m->seq, std::format("{} found you in {:.0f} s", who, m->f));
            }
            return;
        case Type::Cancel:
            end_minigame(m->seq, who + " called the game off");
            return;
        case Type::Kill:
            feed_.add(m->n);
            return;
        case Type::Stamina:
            partner_stamina_pct_ = m->a;
            return;
        case Type::DuelStart:
            if (apart_ || (duel_.on() && duel_.seq >= m->seq)) return;  // apart: theirs ends when they hear of it
            if (duel_.on()) duel_finish();
            duel_.start(m->seq, now_ms);
            duel_begin();
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("{} challenges you to a duel! Best of 3, nobody dies. Round 1 in 3...", who),
                               false, 4000, true);
            log::info("Co-op: game: '{}' started a duel", who);
            return;
        case Type::DuelHit:
            if (duel_.on() && duel_.seq == m->seq) on_duel_hit(m->a, m->n, now_ms);
            return;
        case Type::DuelLost:
            if (duel_.on() && duel_.seq == m->seq && duel_.they_lost(m->a, now_ms)) {
                duel_heal();
                guest_hits_set_duel(false);
                render::hud_notice(render::NoticeSlot::Chat,
                                   std::format("You win round {}!  (you {} - {} {})", m->a, duel_.mine, duel_.theirs, who),
                                   false, 4000, true);
            }
            return;
        case Type::FishStart:
            if (fish_.on && fish_.seq >= m->seq) return;
            fish_.start(m->seq, now_ms, m->n, capture_fish().points);
            fish_shown_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("{} started a fishing contest: {} minutes, keep your fish! River 1, sea 2, "
                                           "legendary 5 points. GO!",
                                           who, m->n / 60),
                               false, 6000, true);
            return;
        case Type::FishScore:
            if (fish_.on && fish_.seq == m->seq && m->n > fish_.theirs) {
                fish_.their_score(m->seq, m->n);
                render::hud_notice(render::NoticeSlot::Chat,
                                   std::format("{} caught a fish! You {} - {} {}", who, fish_.mine, fish_.theirs, who),
                                   false, 4000, true);
            }
            return;
    }
}

void CoopLink::update_race(uint32_t now_ms) {
    if (!race_.on) return;
    const std::string who = partner_.empty() ? std::string("The other player") : partner_;
    const int32_t to_go = static_cast<int32_t>(race_.go_ms - now_ms);
    if (to_go > 0) {
        const int n = (to_go + 999) / 1000;
        if (n != race_count_shown_) {
            race_count_shown_ = n;
            render::hud_notice(render::NoticeSlot::Chat, std::format("Race to the pin: {}", n), false, 1500, true);
        }
        return;
    }
    if (race_count_shown_ != 0) {
        race_count_shown_ = 0;
        render::hud_notice(render::NoticeSlot::Chat, "GO! Race to the pin on your map", false, 3000, true);
        log::info("Co-op: race to the pin started ({:.0f}, {:.0f})", race_.target.x, race_.target.z);
    }
    if (now_ms - race_.go_ms > quick_chat::kRaceMaxMs) {
        race_.on = false;
        render::hud_notice(render::NoticeSlot::Chat, "Race over: time's up", true, 6000, true);
        return;
    }
    if (race_.mine < 0.0f && now_ms - race_pos_ms_ >= 100) {
        race_pos_ms_ = now_ms;
        const uint32_t own = capture_own_player_key();
        if (const auto at = own ? game::actor_world_position(own) : std::nullopt) {
            if (const auto t = race_.step(*at, now_ms)) {
                quick_chat::Msg d;
                d.kind = quick_chat::Kind::RaceDone;
                d.pos = {*t, 0.0f, 0.0f};
                session_.send_reliable(proto::RelKind::Chat, quick_chat::encode(d), now_ms);
                render::hud_notice(render::NoticeSlot::Chat,
                                   race_.theirs >= 0.0f ? std::format("You reached the pin in {:.1f} s", *t)
                                                        : std::format("You reached the pin first: {:.1f} s!", *t),
                                   false, 6000, true);
                log::info("Co-op: race: we reached the pin in {:.1f} s", *t);
            } else if (now_ms - race_shown_ms_ >= 5000) {
                race_shown_ms_ = now_ms;
                const float dx = at->x - race_.target.x, dz = at->z - race_.target.z;
                render::hud_notice(render::NoticeSlot::Chat,
                                   std::format("Race: {:.0f} m to the pin", std::sqrt(dx * dx + dz * dz)), false, 4000,
                                   true);
            }
        }
    }
    const std::string r = race_.result();
    if (!r.empty()) {
        const std::string line = r == "won"    ? std::format("You win the race! {:.1f} s vs {:.1f} s", race_.mine, race_.theirs)
                                 : r == "lost" ? std::format("{} wins the race: {:.1f} s vs your {:.1f} s", who, race_.theirs, race_.mine)
                                               : std::format("Race: a tie at {:.1f} s", race_.mine);
        render::hud_notice(render::NoticeSlot::Chat, line, false, 10000, true);
        log::info("Co-op: race result: {}", line);
        race_.on = false;
    }
}

void CoopLink::update_revive(bool connected, uint32_t now_ms) {
    // Our own deaths and revives, counted by local_capture whether or not this is on.
    const auto life = capture_own_life();
    if (!life_seeded_) {
        life_seeded_ = true;
        life_deaths_ = life.deaths, life_revives_ = life.revives, life_self_ = life.self_revives;
    }
    const bool died = life.deaths != life_deaths_, revived = life.revives != life_revives_;
    if (life.self_revives != life_self_) revive_dead_.on_self_revive(now_ms);
    life_deaths_ = life.deaths, life_revives_ = life.revives, life_self_ = life.self_revives;
    if (died) {
        const uint32_t seq = revive_dead_.on_dead(now_ms);
        if (revive_on_ && connected) {
            session_.send_reliable(proto::RelKind::Revive, revive::encode({revive::Type::Down, seq}), now_ms);
        }
    }
    // A ReviveAck we missed, or a death told in the middle of a loading: the game itself says that we stand.
    const bool missed = !died && !revived && revive_dead_.dead && rescue_.surely_up(now_ms);
    if (missed) log::info("Co-op: revive: we are up, though no message said so; {}", death_scene_diag());
    if ((revived && revive_dead_.dead) || missed || revive_dead_.loaded(sniffer_world_loading(), local_in_world_)) {
        if (revive_dead_.by_friend && !revive_dead_.self_reviving) {
            render::hud_notice(render::NoticeSlot::Chat, partner_or("The other player") + " revived you!", false, 5000,
                               true);
        }
        revive_dead_.on_up();
        if (revive_on_ && connected) {
            session_.send_reliable(proto::RelKind::Revive, revive::encode({revive::Type::Up, revive_dead_.seq}),
                                   now_ms);
        }
    }
    const bool held = input::revive_held() && game_window_in_front();  // every tick: it also learns which pad is in use
    if (!connected) reviver_.on_up();
    rescue_ourselves(connected, held, now_ms);
    if (!connected || !revive_on_ || revive_dead_.dead || apart_) return;
    // The button means something else in a menu. What a death of ours left on the screen is none.
    if ((menu_open() && !death_scene().over) || puppet_local_paused() || sniffer_world_loading()) {
        reviver_.held_ms = 0;
        return;
    }
    // The other player is down: stand by their copy and hold the revive button.
    float distance = -1.0f;
    const uint32_t own = capture_own_player_key();
    const auto at = own ? game::actor_world_position(own) : std::nullopt;
    if (const auto& rs = session_.remote_state(); rs && at) {
        const float dx = at->x - rs->pos.x, dy = at->y - rs->pos.y, dz = at->z - rs->pos.z;
        distance = std::sqrt(dx * dx + dy * dy + dz * dz) - std::fabs(puppet_offset_m());
        if (distance < 0.0f) distance = 0.0f;
    }
    const std::string who = partner_.empty() ? std::string("the other player") : partner_;
    using Step = revive::Reviver::Step;
    const Step step = reviver_.step(distance, held, now_ms);
    if (step == Step::OutOfRange || step == Step::Prompt || step == Step::Holding) {
        render::hud_revive(render::RevivePrompt{who, step != Step::OutOfRange, distance, reviver_.progress()});
    } else if (step == Step::Send) {
        session_.send_reliable(proto::RelKind::Revive, revive::encode({revive::Type::Revive, reviver_.partner_seq}), now_ms);
        render::hud_revive(std::nullopt);
        render::hud_notice(render::NoticeSlot::Chat, "Revive sent to " + who, false, 4000, true);
        log::info("Co-op: revive: we revived '{}' (death {})", who, reviver_.partner_seq);
    }
}

// ReviveReq{player, type 0, 1, 0, free}, see revive.h.
bool CoopLink::request_get_up(uint32_t now_ms) {
    const uint32_t own = capture_own_player_key();
    if (!own) return false;
    std::vector<uint8_t> p(5 + 8, 0);
    const uint16_t op = game::build_4090::kOpReviveReq, len = 8;
    std::memcpy(p.data(), &op, 2);
    std::memcpy(p.data() + 3, &len, 2);
    std::memcpy(p.data() + 5, &own, 4);
    p[10] = 1;
    p[12] = rescue_.asked % 2 == 0;  // free; every second try in this death as it is known to have worked
    if (!sniffer_inject_c2s(std::move(p))) return false;
    revive_dead_.sent(now_ms);
    ++rescue_.asked;
    return true;
}

// Whatever happened to us, to the link or to the other player: we do not stay on the ground (revive.h Rescue).
void CoopLink::rescue_ourselves(bool connected, bool held, uint32_t now_ms) {
    using Act = revive::Rescue::Act;
    revive::Scene s = death_scene();
    // Our death's message can be here a moment before the game's memory shows it.
    if (revive_dead_.dead && (!s.valid || now_ms - revive_dead_.dead_ms < 2000)) s.dead = true;
    // The loading screen of our own respawn sends no message that sniffer_world_loading() knows, and we may not be
    // readable meanwhile.
    if (revive_dead_.self_runs(now_ms) && s.pending == revive::kNoType) {
        s.pending = game::build_4090::kReviveTypeRevivePoint;
    }
    const bool was_dead = rescue_.dead;
    const Act act = rescue_.step(s, sniffer_world_loading() || revive_dead_.waiting(now_ms), held, now_ms);
    if (rescue_.dead != was_dead) {
        log::info("Co-op: revive: we are {}; {}", rescue_.dead ? "down" : "up", death_scene_diag());
        down_hint_ms_ = 0, both_down_told_ = false;
        death_diag_ms_ = now_ms + 5000;
    } else if (death_diag_ms_ && static_cast<int32_t>(now_ms - death_diag_ms_) >= 0) {
        log::info("Co-op: revive: 5 s later; {}", death_scene_diag());
        death_diag_ms_ = 0;
    }
    const auto tell = [](const char* text) { render::hud_notice(render::NoticeSlot::Chat, text, true, 8000, true); };
    if (!local_in_world_) {
        // The title screen after quitting while dead: nobody there to get up.
    } else if (rescue_.dead && connected && reviver_.partner_down && !both_down_told_) {
        both_down_told_ = true;
        down_hint_ms_ = now_ms;
        tell("You are both down: choose a respawn on the death screen. No screen? Hold E (A, cross)");
    } else if (rescue_.no_way_up(s, now_ms) && (!down_hint_ms_ || now_ms - down_hint_ms_ > 30000)) {
        down_hint_ms_ = now_ms;
        tell("No death screen? Hold E (A, cross) for 3 seconds to respawn");
    }
    if (act == Act::None) return;
    static constexpr const char* kActs[] = {"", "end the death scene", "switch the death screen off",
                                            "ask the game for its own respawn", "get up here"};
    bool ok = true;
    if (act == Act::EndScene) {
        ok = death_scene_end();
    } else if (act == Act::GetUp) {
        ok = request_get_up(now_ms);
        revive_dead_.by_friend = false;
        if (!ok) rescue_.acts = 1;  // it may be tried again
    } else {
        death_scene_ask(act);
    }
    if (act == Act::Respawn) tell("Respawning you...");
    if (act == Act::GetUp && ok) tell("Getting you back up...");
    if (act == Act::CloseScreen && rescue_.closes == revive::Rescue::kCloseTries) {
        log::warn("Co-op: revive: the death screen is still on, last try");
    }
    log::info("Co-op: revive: watchdog: {} ({}; {} for {} ms, button {}); {}", kActs[static_cast<int>(act)],
              ok ? "asked" : act == Act::EndScene ? "none runs" : "NOT sent", rescue_.dead ? "down" : "up",
              now_ms - (rescue_.dead ? rescue_.dead_ms : rescue_.up_ms), held ? "held" : "not held", death_scene_diag());
}

void CoopLink::on_revive(const std::vector<uint8_t>& bytes, uint32_t now_ms) {
    const auto m = revive::decode(bytes);
    if (!m) return;
    const std::string who = partner_.empty() ? std::string("The other player") : partner_;
    switch (m->type) {
        case revive::Type::Down:
            reviver_.on_down(m->seq);
            log::info("Co-op: revive: '{}' is down (death {})", who, m->seq);
            return;
        case revive::Type::Up:
            if (reviver_.partner_down) render::hud_notice(render::NoticeSlot::Chat, who + " is back up", false, 4000, true);
            reviver_.on_up();
            render::hud_revive(std::nullopt);
            return;
        case revive::Type::Revive: {
            if (!revive_on_) return;
            const bool loading = sniffer_world_loading();
            if (!capture_own_player_key() || !revive_dead_.accept(m->seq, now_ms, loading)) {
                log::info("Co-op: revive from '{}' for death {} ignored (dead {}, death {}, own revive {}, loading {})",
                          who, m->seq, revive_dead_.dead, revive_dead_.seq, revive_dead_.self_runs(now_ms), loading);
                return;
            }
            const bool ok = request_get_up(now_ms);
            if (!ok) revive_dead_.revive_sent = false;  // their next try counts
            log::info("Co-op: revive: '{}' revived us (death {}): ReviveReq {}", who, m->seq, ok ? "sent" : "NOT sent");
            return;
        }
    }
}

// Why a talk of theirs is not ours to follow now, "" when we stand near enough to be part of it. from: where the
// speaker stands, when their game told; else the other player stands for them.
std::string CoopLink::out_of_earshot(const std::optional<proto::Vec3>& from) const {
    std::string not_here = same_world() ? "" : "not in the same area";
    const uint32_t own = capture_own_player_key();
    const auto at = own ? game::actor_world_position(own) : std::nullopt;
    std::optional<proto::Vec3> them = from;
    if (const auto& rs = session_.remote_state(); !them && rs) them = rs->pos;
    if (not_here.empty() && them && at) {
        const float metres = std::hypot(at->x - them->x, at->y - them->y, at->z - them->z);
        if (metres > voice_line::kEarshot) {
            not_here = std::format("{:.0f} m {}", metres, from ? "from who speaks" : "apart");
        }
    }
    return not_here;
}

// A line their game wrote under a conversation: on our screen.
void CoopLink::on_subtitle(const std::vector<uint8_t>& bytes, uint32_t now_ms) {
    const auto line = subtitles_on_message(bytes, now_ms, out_of_earshot());
    if (!line) return;
    render::hud_notice(render::NoticeSlot::Subtitle, partner_or("The other player") + "'s talk - " + *line, false,
                       subtitle::banner_ms(*line), true);
}

void CoopLink::on_chat(const std::vector<uint8_t>& bytes, uint32_t now_ms) {
    if (const auto mark = log_mark::decode(bytes)) return on_mark(*mark, now_ms);
    const auto m = quick_chat::decode(bytes);
    if (!m) return;
    if (apart_ && (m->kind == quick_chat::Kind::Ping || m->kind == quick_chat::Kind::RaceStart)) return;
    const std::string who = partner_.empty() ? std::string("Other player") : partner_;
    switch (m->kind) {
        case quick_chat::Kind::Ping: {
            const uint32_t own = capture_own_player_key();
            if (own) {
                if (ping_owner_ && ping_owner_ != own) puppet_ping_pin(ping_owner_, std::nullopt);
                puppet_ping_pin(own, m->pos);
                ping_owner_ = own;
                ping_ms_ = now_ms;
            }
            last_ping_ = m->pos;
            last_ping_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat, who + " pinged a spot: look at your map", false, 8000, true);
            log::info("Co-op: '{}' pinged ({:.0f}, {:.0f})", who, m->pos.x, m->pos.z);
            return;
        }
        case quick_chat::Kind::RaceStart:
            race_.start(m->pos, now_ms);
            race_count_shown_ = -1;
            log::info("Co-op: '{}' started a race to ({:.0f}, {:.0f})", who, m->pos.x, m->pos.z);
            return;
        case quick_chat::Kind::RaceDone:
            if (!race_.on) return;
            race_.theirs = m->pos.x;
            if (race_.mine < 0.0f) {
                render::hud_notice(render::NoticeSlot::Chat,
                                   std::format("{} reached the pin first: {:.1f} s", who, race_.theirs), true, 6000, true);
            }
            log::info("Co-op: race: '{}' reached the pin in {:.1f} s", who, race_.theirs);
            return;
        case quick_chat::Kind::Message:
            break;
    }
    const std::string line = who + ": " + quick_chat::kMessages[m->id];
    render::hud_notice(render::NoticeSlot::Chat, line, false, 8000, true);
    log::info("Co-op: quick chat from '{}': {}", who, quick_chat::kMessages[m->id]);
}

// ---- Log marks (log_mark.h) ------------------------------------------------------------------

void CoopLink::make_mark(uint32_t now_ms) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    const log_mark::Msg m{++marks_, ((t.wHour * 60u + t.wMinute) * 60u + t.wSecond) * 1000u + t.wMilliseconds};
    const bool sent = session_.state() == ClientSession::State::Connected &&
                      session_.send_reliable(proto::RelKind::Chat, log_mark::encode(m), now_ms);
    const std::string to = sent ? "sent to " + partner_or("the other player") : std::string("not sent: no connection");
    log::warn("=== MARK {} at {} (our clock), made here, {} ===", m.number, log_mark::clock_text(m.time_ms), to);
    log_mark_state(m.number, now_ms);
    render::hud_notice(render::NoticeSlot::Chat, std::format("Mark {} written, {}", m.number, to), !sent, 4000, true);
}

void CoopLink::on_mark(const log_mark::Msg& m, uint32_t now_ms) {
    marks_ = std::max(marks_, m.number);
    // Each writes many lines. Not one a second: after a stall several real ones arrive together.
    while (!marks_in_.empty() && now_ms - marks_in_.front() > 10000) marks_in_.pop_front();
    if (marks_in_.size() >= 6) return;
    marks_in_.push_back(now_ms);
    const std::string who = partner_or("the other player");
    log::warn("=== MARK {} at {} (their clock), made by '{}' ===", m.number, log_mark::clock_text(m.time_ms), who);
    log_mark_state(m.number, now_ms);
    render::hud_notice(render::NoticeSlot::Chat, std::format("{} made mark {}", who, m.number), false, 4000, true);
}

void CoopLink::note_hit(Hit& h, const proto::GameEvent& ev, uint32_t now_ms) {
    const bool on_enemy = ev.kind == proto::EventKind::GuestHit;
    if ((!on_enemy && ev.kind != proto::EventKind::PlayerHit) || ev.payload.size() < 8) return;
    // Both kinds begin with u32 copy key | u32 attack.
    std::memcpy(&h.copy, ev.payload.data(), 4);
    std::memcpy(&h.attack, ev.payload.data() + 4, 4);
    h.ms = now_ms ? now_ms : 1;
    h.on_enemy = on_enemy;
}

// One picture of our side, to hold against the other player's for the same mark.
// shortcut: quest steps, loot and items on their way are not in it; add them when a mark leaves one of those open.
void CoopLink::log_mark_state(uint32_t number, uint32_t now_ms) {
    const auto at = [](const std::optional<proto::Vec3>& p) {
        return p ? std::format("({:.1f}, {:.1f}, {:.1f})", p->x, p->y, p->z) : std::string("unknown");
    };
    const auto hp = [](int64_t v) { return v >= 0 ? std::to_string(v / 1000) : std::string("?"); };
    const int64_t hp_max = hits_own_hp_max();  // 0 = not known
    const bool linked = session_.state() == ClientSession::State::Connected;
    const uint32_t own = capture_own_player_key();
    const auto me = own && local_in_world_ ? game::actor_world_position(own) : std::nullopt;
    log::info("Mark {}: {}, {} (rtt {:.0f} ms) | in the world {} | loading {} | paused {} | another area {} | down: "
              "us {}, them {}",
              number, session_.role() == ClientSession::Role::Responder ? "host" : "guest",
              linked ? "connected" : "not connected", session_.stats().rtt_ms, local_in_world_ ? "yes" : "no",
              sniffer_world_loading() ? "yes" : "no", puppet_local_paused() ? "yes" : "no", apart_ ? "yes" : "no",
              revive_dead_.dead ? "yes" : "no", reviver_.partner_down ? "yes" : "no");
    log::info("Mark {}: us at {}, hp {} of {}, {}", number, at(me), hp(hits_own_hp()), hp(hp_max ? hp_max : -1),
              capture_own_mounted() ? "mounted or carried" : "on foot");

    std::string them = "nothing from them";
    std::optional<proto::Vec3> says;
    if (const auto& rs = session_.remote_state(); rs && linked) {
        says = rs->pos;
        them = std::format("they say {}, hp {:.0f} of {:.0f}", at(says), rs->health, rs->health_max);
    }
    std::string copy;
    if (const auto p = puppet_spawned() ? puppet_position() : std::nullopt) {
        copy = "their copy here at " + at(p);
        if (says) {
            const float dx = p->x - puppet_offset_m() - says->x, dy = p->y - says->y, dz = p->z - says->z;
            copy += std::format(", {:.1f} m from where they say", std::sqrt(dx * dx + dy * dy + dz * dz));
        }
    } else {
        const char* why = !linked                  ? "not connected"
                          : apart_                  ? "they are in another area"
                          : sniffer_world_loading() ? "our game loads"
                          : !local_in_world_        ? "we are not in the world"
                          : puppet_spawned()        ? "asked for, not in the game yet"
                          : remote_silent_          ? "nothing heard from them for a while"
                          : remote_spawn_ && !deadline_reached(now_ms, copy_wait_until_ms_) ? "a pause after failed loads"
                          : remote_spawn_           ? "about to load"
                          : !last_spawn_            ? "their character's data has not come"
                                                    : "it was removed";
        copy = std::format("their copy not here: {} (failed loads in a row: {})", why, copy_failures_);
    }
    log::info("Mark {}: {} | {}", number, them, copy);

    size_t queued = 0;
    {
        std::lock_guard lock(outbox_mutex_);
        queued = outbox_.size();
    }
    log::info("Mark {}: waiting: relays held for one still missing {}, our events not sent yet {} | {}", number,
              ordered_held_.size(), queued, describe());
    const auto hit = [now_ms](const Hit& h) {
        return h.ms ? std::format("{:.1f} s ago, {} (copy 0x{:08X}, attack 0x{:08X})", (now_ms - h.ms) / 1000.0,
                                  h.on_enemy ? "a player's blow on an enemy" : "an enemy's blow on a player", h.copy,
                                  h.attack)
                    : std::string("none yet");
    };
    // Received, not applied: what became of it is in the hit modules' own lines (capped).
    log::info("Mark {}: last hit sent: {} | last hit received: {}", number, hit(hit_out_), hit(hit_in_));
    log::info("Mark {}: of ours hidden {}, enemy zone: {}", number, suppress_hidden_count(),
              suppress_zone_on() ? suppress_hud_text() : std::string("off here"));
    for (const auto& line : enemy_mark_lines()) log::info("Mark {}: {}", number, line);
}

// Quests and boss fights for both (share_gate.h): give our own answer, switch sharing on or off,
// and tell the player what is missing.
void CoopLink::update_share(bool connected, uint32_t now_ms) {
    using State = ShareGate::State;
    const auto copy = save_backup_state();
    // Not ready before our hooks are in, or ever without them: a yes would promise what we cannot do.
    share_.backup = copy == SaveBackupState::Failed            ? ShareGate::Backup::Failed
                    : copy == SaveBackupState::Done && g_ready ? ShareGate::Backup::Done
                                                               : ShareGate::Backup::Pending;
    if (connected && share_.answer_due(now_ms) &&
        session_.send_reliable(proto::RelKind::Share, share_.encode(), now_ms)) {
        share_.on_sent(now_ms);
    }
    // Never with ourselves through cdmp_peer (no strict roles): our own quest steps would come back.
    const State state = connected && strict_roles_ ? share_.shown(now_ms) : State::Off;
    set_story_role(state != State::Sharing                                     ? StoryRole::Off
                   : session_.role() == ClientSession::Role::Responder ? StoryRole::Host
                                                                       : StoryRole::Guest);
    if (state == share_told_) return;
    share_told_ = state;
    const std::string who = partner_or("the other player");
    std::string text;
    switch (state) {
        case State::Off: break;
        case State::OnlyThem:
            text = who + " wants to share quests and boss fights: close the game, turn it on in the launcher too, "
                         "and start the game from the launcher";
            break;
        case State::NoAnswer:
            text = "quests and boss fights are not shared: no answer from " + who + "'s game (an older Crimson Together?)";
            break;
        case State::OnlyMe:
            text = "quests and boss fights are not shared: " + who + " has not turned it on in the launcher";
            break;
        case State::BackupFailed:
            text = "quests and boss fights are not shared: your save could not be backed up. Save once in the game, "
                   "then close it and start it again (the reason is in CrimsonTogether.log)";
            break;
        case State::TheirBackupFailed:
            text = "quests and boss fights are not shared: " + who + "'s save could not be backed up. They should save "
                   "once, then close the game and start it again";
            break;
        case State::BackingUp:
            text = "you share quests and boss fights as soon as both games are up and both saves are backed up";
            break;
        case State::Sharing:
            text = "you now share quests and boss fights with " + who;
            if (story_role() == StoryRole::Guest) text += " (the host leads the story: do quest steps with them)";
            break;
    }
    if (!text.empty()) log::info("Co-op: {}", text);
    render::hud_notice(render::NoticeSlot::Story, text, state != State::Sharing && state != State::BackingUp, 15000);
}

void CoopLink::update_map_pin(bool connected, uint32_t now_ms) {
    if (!map_pin_ || !g_ready) return;
    // While their copy is loaded here it carries its own minimap/world-map
    // icon (puppet_minimap), and a pin on top would be a second marker. The
    // pin is for when it is not, or not with them: far away, after a loading
    // screen, or while they ride, from the position they report.
    std::optional<proto::Vec3> where;
    if (connected && local_in_world_ && last_remote_ms_ && now_ms - last_remote_ms_ < kRemoteSilenceMs) {
        const bool icon = puppet_minimap_offset() > 0;
        if (const auto drawn = puppet_position_with_them()) {
            if (!icon) where = drawn;
        } else if (const auto& rs = session_.remote_state()) {
            where = rs->pos;
        }
    }
    if (puppet_marks_hidden()) where.reset(), pin_wanted_ms_ = 0;  // hide and seek, or another area
    if (where) pin_wanted_ms_ = now_ms;
    if (!where) {
        // Brief gaps (a missed position read) must not make it blink.
        if (pin_owner_ && now_ms - pin_wanted_ms_ > 2000) {
            puppet_map_pin(pin_owner_, std::nullopt);
            pin_owner_ = 0;
            log::info("Co-op: map pin of the other player removed");
        }
        return;
    }
    const uint32_t owner = capture_own_player_key();
    if (!owner) return;
    if (pin_owner_ && pin_owner_ != owner) {  // another save was loaded
        puppet_map_pin(pin_owner_, std::nullopt);
        pin_owner_ = 0;
    }
    const float dx = where->x - pin_pos_.x, dz = where->z - pin_pos_.z;
    const bool moved = dx * dx + dz * dz > 3.0f * 3.0f;
    // Move it once a second at most (each move is a Remove + Create for the
    // map UI), and repeat it now and then in case a loading screen dropped it.
    if (pin_owner_ == owner && (now_ms - pin_ms_ < 1000 || (!moved && now_ms - pin_ms_ < 10000))) return;
    if (!pin_owner_) {
        log::info("Co-op: map pin of the other player at ({:.0f}, {:.0f})", where->x, where->z);
    }
    puppet_map_pin(owner, where, /*replace=*/pin_owner_ == owner);
    pin_owner_ = owner;
    pin_pos_ = *where;
    pin_ms_ = now_ms;
}

// Phase 5 (native_suppress.h). Guest: its zone around the host, ticked even
// while unlinked (that turns it off and gives its enemies back). Host: the
// answer again when it changed.
void CoopLink::update_enemy_zone(bool linked, const std::optional<proto::Vec3>& local_pos, uint32_t now_ms) {
    ZoneInput in;
    in.linked = linked;
    in.in_world = local_in_world_;
    in.echo = partner_.rfind("cdmp_peer", 0) == 0;
    in.me = local_pos;
    // Where the host really is: what it says itself (through cdmp_peer: this very spot), because its copy stays
    // behind while it rides. Else its copy here, without the sideways offset it is drawn with.
    if (auto p = puppet_remote_position()) {
        in.host = p;
    } else if (auto drawn = puppet_position()) {
        drawn->x -= puppet_offset_m();
        in.host = drawn;
    }
    if (const auto& rs = session_.remote_state()) in.host_dead = rs->health_max > 0 && rs->health <= 0.0f;
    if (auto request = suppress_tick(in); request && linked) {
        session_.send_reliable(proto::RelKind::EnemyZone, proto::encode_enemy_zone(*request), now_ms);
    }
    if (!linked) return;
    if (auto answer = enemy_zone_update()) {
        session_.send_reliable(proto::RelKind::EnemyZone, proto::encode_enemy_zone(*answer), now_ms);
    }
}

// The other side's EnemyZone: the guest's request (host) or the host's
// answer (guest). Through cdmp_peer both come back here, each to its half.
void CoopLink::on_enemy_zone(const std::vector<uint8_t>& bytes, uint32_t now_ms) {
    // A real guest asks a few times a minute at most.
    while (!zone_msgs_in_.empty() && now_ms - zone_msgs_in_.front() > 10000) zone_msgs_in_.pop_front();
    if (zone_msgs_in_.size() >= 20) {
        if (zone_refused_++ % 100 == 0) log::warn("Co-op: too many enemy zone messages; ignored ({} so far)", zone_refused_);
        return;
    }
    zone_msgs_in_.push_back(now_ms);
    const auto msg = proto::decode_enemy_zone(bytes);
    if (!msg) {
        if (zone_refused_++ % 100 == 0) log::warn("Co-op: malformed enemy zone message ({} bytes) ignored", bytes.size());
        return;
    }
    const bool host = session_.role() == ClientSession::Role::Responder;
    if (strict_roles_ && msg->answer() == host) {
        // Only a guest asks and only a host answers.
        if (zone_refused_++ % 100 == 0) log::warn("Co-op: an enemy zone message for the other role; ignored");
        return;
    }
    if (msg->answer()) {
        suppress_on_answer(*msg);
    } else {
        session_.send_reliable(proto::RelKind::EnemyZone, proto::encode_enemy_zone(enemy_on_zone_request(*msg)),
                               now_ms);
    }
}

// Our bow aim (EventKind::Aim): a change goes at most 20 times a second, and four times a second without one so
// that a lost datagram heals.
void CoopLink::send_aim(uint32_t now_ms) {
    const auto aim = puppet_own_aim();
    if (!aim) return;
    // The game does not wrap the yaw again after a turn: aiming backwards it can sit just past pi.
    const float now[2] = {std::remainder(aim->yaw, 2 * std::numbers::pi_v<float>), aim->pitch};
    const bool moved = std::fabs(now[0] - aim_sent_[0]) > 0.02f || std::fabs(now[1] - aim_sent_[1]) > 0.02f;
    if (now_ms - aim_sent_ms_ < (moved ? 50u : 250u)) return;
    std::memcpy(aim_sent_, now, sizeof now);
    aim_sent_ms_ = now_ms;
    std::vector<uint8_t> b(sizeof now);
    std::memcpy(b.data(), now, sizeof now);
    session_.send_event({proto::EventKind::Aim, std::move(b)}, now_ms);
}

void CoopLink::remove_puppet(uint32_t now_ms) {
    if (puppet_remove()) spawn_not_before_ms_ = now_ms + kRespawnAfterRemoveMs;
}

// What only makes sense in one world for both, as if they had never been here. Their enemies go, ours come
// back (phase 5) if `restore`.
void CoopLink::drop_shared_world(uint32_t now_ms, bool restore) {
    remove_puppet(now_ms);
    remote_spawn_.reset();
    remote_generation_ = 0;
    suppress_stop(restore);
    enemy_reset_partner();
    pairs_reset();
}

// Our scenes and our area, for the other player's game.
void CoopLink::tell_place(uint32_t now_ms) {
    if (const uint32_t area = PlayerPlace::known(capture_area()); area != area_) {
        area_ = area;
        area_ms_ = now_ms;
    }
    const bool arrived = local_in_world_ && !sniffer_world_loading() && now_ms - area_ms_ >= kArrivedMs;
    const PlayerPlace place{PlayerPlace::next(place_told_.area, area_, arrived), boss_cutscene()};
    // Leaving cannot wait: a scene often ends right before, and our position is already of the next area.
    const bool leaving = place.area == PlayerPlace::kOnTheWay && place_told_.area != PlayerPlace::kOnTheWay;
    if (place == place_told_ || (!leaving && now_ms - place_told_ms_ < kPlaceEveryMs) ||
        !session_.send_reliable(proto::RelKind::Loading, PlayerPlace::encode(place), now_ms)) {
        return;
    }
    place_told_ = place;
    place_told_ms_ = now_ms;
    log::info("Co-op: told the other player: area {}{}", place.area, place.scene ? ", in a scene" : "");
    update_apart(now_ms);
}

// After either of us moved. In another area every position of theirs is a meaningless spot here, so what
// hangs on one stops, and starts from nothing once we are in the same area again. At once with each notice,
// not in the next update: both sides then see the same moves, and what one starts anew the other does too.
// shortcut: a trip shorter than the link's delay (seconds without a datagram) can leave an enemy copy standing or
// missing, number the notices if that ever shows.
void CoopLink::update_apart(uint32_t now_ms) {
    const bool apart = PlayerPlace::apart(place_told_.area, their_place_.area);
    if (apart == apart_) return;
    apart_ = apart;
    log::info("Co-op: we are in {} (ours {}, theirs {})",
              apart ? "different areas: nothing of the world is shared until we meet again" : "the same area again",
              place_told_.area, their_place_.area);
    const bool duel = apart && duel_.on();
    if (duel) duel_finish();
    // Our own way out unloads our enemies anyway: they are not wanted in the next area.
    drop_shared_world(now_ms, /*restore=*/place_told_.area != PlayerPlace::kOnTheWay);
    remote_silent_ = true;  // loaded again where they are then, as after a silence
    puppet_marks_set_hidden(apart);
    if (apart) {
        render::hud_notice(render::NoticeSlot::Chat,
                           partner_or("The other player") + " is in another area" + (duel ? ": the duel is off" : ""),
                           false, 8000, true);
    }
}

void CoopLink::forget_partner(uint32_t now_ms) {
    set_story_role(StoryRole::Off);
    drop_shared_world(now_ms, /*restore=*/true);  // a new partner is asked anew
    last_spawn_.reset();
    puppet_pet(std::nullopt);
    remote_silent_ = false;
    // A new partner (or the same one after a reconnection) starts its silence
    // count now, not from before the link was lost: otherwise their fresh
    // character was removed and loaded again at once (live test, 21:03:53).
    last_remote_ms_ = now_ms;
    clock_.reset();
    delay_.reset();
    peer_load_.reset();
    loading_sent_ = false;
    place_told_ = their_place_ = {};
    if (apart_) puppet_marks_set_hidden(false);
    apart_ = false;
    ordered_in_ = 0;
    ordered_held_.clear();
    zone_msgs_in_.clear();
    items_reset();
    // Also when the link was never seen lost: their game can be back before our timeout.
    if (voice_) voice_->reset();
    update_minigames(false, now_ms);
    race_.on = false;
    reviver_.on_up();
}

void CoopLink::deliver_ordered(proto::RelKind kind, std::vector<uint8_t> payload) {
    if (kind == proto::RelKind::Equip) {
        // Keep the latest gear with the spawn data too, for (re)loads.
        if (last_spawn_) merge_equip(*last_spawn_, payload);
        if (remote_spawn_) merge_equip(*remote_spawn_, payload);
        if (puppet_spawned()) {
            puppet_event(proto::GameEvent{proto::EventKind::Equip, std::move(payload)}, 0, delay_ms_);
        }
    } else if (payload.size() >= 2 && bag::is_op(static_cast<uint16_t>(payload[0] | (payload[1] << 8)))) {
        puppet_bag(payload, delay_ms_);  // kept for a copy that is not loaded yet
    } else if (puppet_spawned()) {
        puppet_event(proto::GameEvent{proto::EventKind::Relay, std::move(payload)}, 0, delay_ms_);
    }
}

// Host: its guest sends its character, its gear, its hits on our enemies.
// Guest: its host also sends its enemies and their hits on us, and the time.
bool CoopLink::accepts(proto::EventKind kind) const {
    if (!strict_roles_) return true;
    const bool host = session_.role() == ClientSession::Role::Responder;
    switch (kind) {
        case proto::EventKind::EnemyAct:
        case proto::EventKind::EnemyPos:
        case proto::EventKind::PlayerHit:
        case proto::EventKind::TimeSync:
        case proto::EventKind::Weather:
            return !host;
        case proto::EventKind::GuestHit:
            return host;
        default:
            return true;
    }
}

bool CoopLink::accepts(proto::RelKind kind) const {
    if (!strict_roles_) return true;
    const bool host = session_.role() == ClientSession::Role::Responder;
    switch (kind) {
        case proto::RelKind::EnemySpawn:
        case proto::RelKind::EnemyRemove:
        case proto::RelKind::EnemyState:
        case proto::RelKind::EnemyTwin:
        case proto::RelKind::People:
        case proto::RelKind::Story:
            return !host;
        case proto::RelKind::CopyPose:
            return host;
        default:
            return true;
    }
}

void CoopLink::on_event(const proto::GameEvent& ev, uint32_t now_ms) {
    sync_partner(now_ms);
    if (ev.kind == proto::EventKind::Voice) {  // both roles talk
        if (voice_) voice_->on_packet(ev.payload, now_ms);
        return;
    }
    if (!accepts(ev.kind)) {
        if (refused_by_role_++ % 500 == 0) {
            log::warn("Co-op: the other player sent something only the other role sends (kind {}); ignored "
                      "({} so far)",
                      static_cast<int>(ev.kind), refused_by_role_);
        }
        return;
    }
    ++events_in_;
    last_remote_ms_ = now_ms;
    if (ev.kind == proto::EventKind::Damage) {  // about our world, not the copy
        // Never while our natives are hidden: the host's copies stand in for them.
        if (same_world() && !suppress_zone_on()) apply_remote_damage(ev.payload);
        return;
    }
    if (ev.kind == proto::EventKind::PlayerHit) {  // about us, not the copy
        note_hit(hit_in_, ev, now_ms);
        if (same_world()) hits_on_event(ev, delay_ms_);
        return;
    }
    if (ev.kind == proto::EventKind::TimeSync) {  // about our world
        if (same_world()) time_sync_on_event(ev);
        return;
    }
    if (ev.kind == proto::EventKind::Weather) {  // about our world
        if (same_world()) weather_sync_on_event(ev);
        return;
    }
    if (ev.kind == proto::EventKind::Aim) {  // their copy's bow pose
        // shortcut: applied on arrival, so it runs ahead of the delayed moves; queue it with them if that shows.
        float aim[2];
        if (ev.payload.size() != sizeof aim) return;
        std::memcpy(aim, ev.payload.data(), sizeof aim);
        // NaN and infinity fail both.
        if (std::fabs(aim[0]) <= 3.15f && std::fabs(aim[1]) <= 1.58f) puppet_aim({aim[0], aim[1]});
        return;
    }
    if (ev.kind == proto::EventKind::GuestHit) {  // about our enemies
        note_hit(hit_in_, ev, now_ms);
        if (same_world()) guest_hits_on_event(ev, delay_ms_);
        return;
    }
    if (ev.kind == proto::EventKind::EnemyAct || ev.kind == proto::EventKind::EnemyPos) {
        // The other player's enemies: their timestamps are on the same clock
        // as the other player's own events, but sampled by the mod rather than
        // stamped ahead by the game: with the same shift they reached the copy
        // only 50-100 ms before it drew them (the other player's 230-300 ms) and
        // 12-38% came too late, a snap instead of a glide (a player 12-03 23:51).
        // The player sees this lead as delay: a swing starts that much before the body gets there. 100 is enough
        // since steps wait at most 100 ms for their turn (move_hold_for) and not the whole playout delay.
        constexpr int64_t kEnemyLeadMs = 100;
        if (const auto offset = clock_.offset()) {
            enemy_on_event(ev, *offset + static_cast<int64_t>(delay_ms_) + kEnemyLeadMs, delay_ms_);
        }
        return;
    }
    // 0.5.53 (a player 12-09, 0.5.52): the action sent with the character came before the copy
    // existed and was dropped here, so the first load still had none. Keep it first.
    puppet_note_pre_action(ev);
    if (!puppet_spawned()) return;
    if (const uint64_t ts = event_timestamp(ev)) {
        const uint64_t local = capture_game_clock_ms();
        if (local == 0) {
            // Our own clock is learnt from our own player's messages; it
            // appears as soon as we move or turn.
            if (events_waiting_clock_++ % 400 == 0) {
                log::info("Co-op: waiting for our own game clock (move once)");
            }
            return;
        }
        clock_.add(local, ts, now_ms);
        // How late it came compared with the fastest transit (the applied
        // offset): what the playout delay has to cover.
        if (const auto off = clock_.offset()) {
            delay_.add_lateness(static_cast<int64_t>(local) - static_cast<int64_t>(ts) - *off, now_ms);
        }
    }
    const auto offset = clock_.offset();
    if (!offset) return;
    const int64_t shift = *offset + static_cast<int64_t>(delay_ms_);
    if (ev.kind == proto::EventKind::Relay && fx_on_event(ev.payload, shift, delay_ms_)) return;
    puppet_event(ev, shift, delay_ms_);
}

void CoopLink::on_reliable(const ReliableChannel::Message& msg, uint32_t now_ms) {
    sync_partner(now_ms);
    if (!accepts(msg.kind)) {
        if (refused_by_role_++ % 500 == 0) {
            log::warn("Co-op: the other player sent a message only the other role sends (kind {}); ignored "
                      "({} so far)",
                      static_cast<int>(msg.kind), refused_by_role_);
        }
        return;
    }
    if (msg.kind == proto::RelKind::Spawn) {
        // A real player sends its character when it loads (twice, 1.5 s
        // apart, at a save load), not in a loop: each one reloads the copy.
        while (!spawns_in_.empty() && now_ms - spawns_in_.front() > 10000) spawns_in_.pop_front();
        if (spawns_in_.size() >= 4) {
            log::warn("Co-op: the other player's character came {} times in 10 s; ignored", spawns_in_.size() + 1);
            return;
        }
        spawns_in_.push_back(now_ms);
        auto info = proto::decode_spawn(msg.bytes);
        if (!info) {
            log::warn("Co-op: malformed spawn data ({} bytes) ignored", msg.bytes.size());
            return;
        }
        log::info("Co-op: received the other player's character ({} bytes, player 0x{:08X}, "
                  "spawn {})",
                  msg.bytes.size(), info->player_key, info->generation);
        puppet_pet(std::nullopt);  // theirs comes again right after, if they have one
        puppet_forget_their_horse();
        puppet_bag_reset();        // a new load of theirs shows what is on them
        last_spawn_ = *info;
        remote_spawn_ = std::move(*info);
        remote_silent_ = false;
        // A new load from them (other gear, another save): try it at once.
        copy_failures_ = 0;
        copy_wait_until_ms_ = now_ms;
    } else if (msg.kind == proto::RelKind::Pet) {
        if (auto pet = proto::decode_pet(msg.bytes)) {
            puppet_pet(pet->load.empty() ? std::nullopt : std::move(pet));
        } else {
            log::warn("Co-op: malformed pet data ({} bytes) ignored", msg.bytes.size());
        }
    } else if (msg.kind == proto::RelKind::Equip || msg.kind == proto::RelKind::Relay) {
        if (msg.bytes.size() < 4 || msg.bytes.size() > 4 + proto::kMaxEventPayload) return;
        uint32_t seq = 0;
        std::memcpy(&seq, msg.bytes.data(), 4);
        if (seq < ordered_in_) return;  // stale
        if (ordered_held_.size() < 256) {
            ordered_held_[seq] = {msg.kind, std::vector<uint8_t>(msg.bytes.begin() + 4, msg.bytes.end())};
        }
        for (auto it = ordered_held_.find(ordered_in_); it != ordered_held_.end();
             it = ordered_held_.find(ordered_in_)) {
            auto [kind, payload] = std::move(it->second);
            ordered_held_.erase(it);
            ++ordered_in_;
            deliver_ordered(kind, std::move(payload));
        }
    } else if (msg.kind == proto::RelKind::EnemySpawn) {
        // In our loading screens too: the copy waits in the relay (load_waiting) until we are in the world, and
        // takes in there what happens to it meanwhile, its death too.
        if (!apart_) enemy_on_spawn(msg.bytes);  // apart: sent before they heard of it, and again once we meet
    } else if (msg.kind == proto::RelKind::EnemyTwin) {
        if (!apart_) enemy_on_twin(msg.bytes);
    } else if (msg.kind == proto::RelKind::People) {
        if (!apart_) enemy_on_people(msg.bytes);
    } else if (msg.kind == proto::RelKind::CopyPose) {
        enemy_on_pose(msg.bytes);
    } else if (msg.kind == proto::RelKind::EnemyState) {
        enemy_on_state(msg.bytes, delay_ms_);
    } else if (msg.kind == proto::RelKind::EnemyRemove) {
        enemy_on_remove(msg.bytes);
    } else if (msg.kind == proto::RelKind::EnemyZone) {
        on_enemy_zone(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Chat) {
        on_chat(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Revive) {
        on_revive(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Game) {
        on_game(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Share) {
        share_.on_message(msg.bytes);
        update_share(true, now_ms);  // at once: their first quest step can be right behind their yes
    } else if (msg.kind == proto::RelKind::Story) {
        if (story_shared()) story_on_message(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Boss) {
        if (story_shared()) boss_on_message(msg.bytes, now_ms);  // apart too: a win of theirs counts for our next try
    } else if (msg.kind == proto::RelKind::Pair) {
        if (strict_roles_ && !apart_) pairs_on_message(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Item) {
        items_on_message(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Subtitle) {
        on_subtitle(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::LineVoice) {
        const auto line = voice_line::decode(msg.bytes);
        voice_on_message(msg.bytes, now_ms, out_of_earshot(line ? line->from : std::nullopt));
    } else if (msg.kind == proto::RelKind::Loading) {
        if (const auto place = PlayerPlace::decode(msg.bytes)) {
            if (place->scene && !their_place_.scene) {
                log::info("Co-op: '{}' is watching a scene", partner_);
                render::hud_notice(render::NoticeSlot::Chat, partner_or("The other player") + " is watching a scene", false,
                                   8000, true);
            }
            their_place_ = *place;
            update_apart(now_ms);
            return;
        }
        const auto loading = PeerLoadWatch::decode(msg.bytes);
        if (!loading) return;
        if (peer_load_.on_notice(*loading, now_ms)) {
            log::info("Co-op: '{}' {}", partner_, *loading ? "is loading" : "finished loading");
        }
    } else if (msg.kind == proto::RelKind::Despawn && msg.bytes.size() >= 4) {
        uint32_t gen = 0;
        std::memcpy(&gen, msg.bytes.data(), 4);
        if (gen == remote_generation_) {
            log::info("Co-op: the other player left (spawn {})", gen);
            puppet_remove();
            remote_generation_ = 0;
        }
    }
}

std::string CoopLink::describe() const {
    const auto off = clock_.offset();
    const auto target = clock_.target();
    const auto worst = delay_.worst();
    return std::format("co-op: other player {}{} | events in {} | clock offset {} (target {}) | "
                       "playout delay {} ms (target {}, worst late {}, range {}-{}, snaps {}) | "
                       "reliable pending {} | outbox dropped {} (must-arrive {})",
                       puppet_spawned() ? "loaded" : "not loaded", peer_load_.peer_loading() ? ", loading" : "",
                       events_in_, off ? std::format("{} ms", *off) : std::string("unknown"),
                       target ? std::format("{} ms", *target) : std::string("-"), delay_ms_, delay_.target(),
                       worst ? std::format("{} ms", *worst) : std::string("-"), delay_.floor_ms(), delay_.cap_ms(),
                       delay_.snaps(), session_.reliable_pending(), outbox_dropped_, outbox_dropped_reliable_);
}

}  // namespace cdmp::net
