#pragma once
// What the overlay shows: a status panel and a marker over the other player.
// The network thread publishes data with hud_update(); the render hook calls
// hud_draw() once per frame on the game's present thread.

#include <optional>
#include <string>
#include <vector>

#include "common/boss_state.h"
#include "common/protocol.h"
#include "mod/game/player_reader.h"

namespace cdmp::render {

struct HudData {
    bool connected = false;
    std::string peer_name;
    float rtt_ms = 0.0f;
    std::optional<game::PlayerSnapshot> local;
    std::string local_status;
    std::optional<proto::PlayerState> remote;
    std::string peer_problem;  // why we cannot connect, or another mod build ("" if none), in English
    bool other_version = false;  // peer_problem: both need the same build
    bool host_silent = false;  // guest: the host is in the room and does not answer (an older mod tells us nothing else)
    int relay_status = 0;      // net::relay::Status of a relay that refused us (0 = none / joined)
    int relay_other_guests = 0;  // NoHost: other guests wait on the same code (both picked Join)
    int relay_alone_min = 0;     // NoHost and nobody else: minutes waited alone (0.5.98)
    std::string enemy_zone;    // phase 5: whose enemies the guest sees ("" = nothing to say)
    bool hide_remote_marker = false;
    float remote_stamina = -1.0f;
    bool remote_talking = false;   // their push-to-talk voice is playing  // 0..1 from their Stamina messages (-1 = unknown)  // hide and seek: the seeker does not see where they are
    std::string peer_loading;  // the other player's name while their game loads ("" = not loading)
    std::string traffic;       // one line: rates, ping, loss, playout delay (traffic_stats.h)
    std::vector<std::string> traffic_top;  // the top kinds of message of the last second
};

struct HudOptions {
    bool self_marker = false;  // dev aid: draw a cross on our own character
    bool english = true;       // the panel's texts in English (else Spanish)
    int voice_key = 0;         // push-to-talk virtual-key code (0 = voice off)
    bool by_launcher = true;   // false: the panel stays away until the friend is connected (F8 shows it)
};

void hud_configure(const HudOptions& options);
void hud_update(HudData data);
void hud_draw(float width, float height);

// Things the player must know that are not network state, like a game version that is not
// supported yet (co-op off). Shown in
// colour at the top of the panel, and for the first kNoticeBannerMs as a banner at the top
// of the screen even while the panel is hidden with F8. Any thread; "" clears the slot.
// Item, Chat: gone from the panel together with their banner. Subtitle: a banner only.
enum class NoticeSlot { GameBuild = 0, Character = 1, Duplicate = 2, Chat = 3, Story = 4, Boss = 5, Item = 6,
                        Subtitle = 7 };
inline constexpr int kNoticeSlots = 8;
inline constexpr unsigned kNoticeBannerMs = 120000;
// banner_ms: how long the banner shows (Chat: a few seconds); a repeat of the same text restarts it
// only when force_banner is set (quick chat: the same message twice in a row is shown again).
void hud_notice(NoticeSlot slot, std::string text, bool warn, unsigned banner_ms = kNoticeBannerMs,
                bool force_banner = false);
// The other player's bosses that we see as a copy: a bar each at the top centre. Any thread; empty clears them.
void hud_set_bosses(std::vector<boss::Bar> bosses);

// The other player is down: in the lower half of the screen the button to hold, with a ring that fills, or
// how far away they are. Shows with the panel hidden too. Call it every tick while they are down: it goes
// away by itself kRevivePromptMs after the last call, nullopt takes it away at once. Any thread.
struct RevivePrompt {
    std::string name;          // the other player's
    bool in_reach = false;     // near enough to revive them
    float distance_m = -1.0f;  // -1 = unknown
    float progress = 0.0f;     // 0..1: how long the button has been held
};
inline constexpr unsigned kRevivePromptMs = 500;
void hud_revive(std::optional<RevivePrompt> prompt);

}  // namespace cdmp::render
