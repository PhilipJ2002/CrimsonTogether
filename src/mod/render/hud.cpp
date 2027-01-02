#include "mod/render/hud.h"

#include <windows.h>

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <mutex>

#include "common/edge_arrow.h"
#include "common/math3d.h"
#include "common/relay.h"
#include "mod/game/camera_reader.h"
#include "mod/input/pad.h"
#include "mod/log.h"
#include "mod/render/dx12_hook.h"

namespace cdmp::render {
namespace {

constexpr float kHeadHeight = 2.1f;  // marker above the character's feet (m)
constexpr ImU32 kAccent = IM_COL32(230, 70, 60, 255);
constexpr ImU32 kShadow = IM_COL32(0, 0, 0, 200);

std::mutex g_mutex;
HudData g_data;
HudOptions g_options;

struct Notice {
    std::string text;
    bool warn = false;
    ULONGLONG since = 0;  // GetTickCount64 when set
    unsigned banner_ms = kNoticeBannerMs;
};
Notice g_notices[kNoticeSlots];
std::vector<boss::Bar> g_bosses;
std::optional<RevivePrompt> g_revive;
ULONGLONG g_revive_since = 0;

void text_shadowed(ImDrawList* dl, ImVec2 pos, ImU32 color, const char* text);

// Banner at the top centre of the screen for each notice younger than kNoticeBannerMs. Returns where they end.
float draw_notice_banners(const Notice (&notices)[kNoticeSlots], float width) {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ULONGLONG now = GetTickCount64();
    float y = 14;
    for (const auto& n : notices) {
        if (n.text.empty() || now - n.since > n.banner_ms) continue;
        const auto slot = static_cast<NoticeSlot>(&n - notices);
        const bool own_words = slot == NoticeSlot::Chat || slot == NoticeSlot::Item || slot == NoticeSlot::Subtitle;
        const std::string line = own_words ? n.text : "Crimson Together: " + n.text;
        const float wrap = width * 0.6f;  // a subtitle can be a few sentences long
        const ImVec2 size = ImGui::CalcTextSize(line.c_str(), nullptr, false, wrap);
        const ImVec2 a((width - size.x) / 2 - 12, y), b((width + size.x) / 2 + 12, y + size.y + 10);
        dl->AddRectFilled(a, b, IM_COL32(15, 15, 15, 215), 4.0f);
        dl->AddRect(a, b, n.warn ? IM_COL32(240, 170, 60, 255) : IM_COL32(90, 200, 120, 255), 4.0f, 2.0f);
        dl->AddText(nullptr, 0.0f, ImVec2(a.x + 13, y + 6), kShadow, line.c_str(), nullptr, wrap);
        dl->AddText(nullptr, 0.0f, ImVec2(a.x + 12, y + 5), IM_COL32_WHITE, line.c_str(), nullptr, wrap);
        y = b.y + 6;
    }
    return y;
}

void text_shadowed(ImDrawList* dl, ImVec2 pos, ImU32 color, const char* text) {
    dl->AddText(ImVec2(pos.x + 1, pos.y + 1), kShadow, text);
    dl->AddText(pos, color, text);
}

void draw_bar(ImDrawList* dl, ImVec2 center, float width, float fraction, ImU32 color) {
    const ImVec2 a(center.x - width / 2, center.y);
    const ImVec2 b(center.x + width / 2, center.y + 5);
    dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 160));
    dl->AddRectFilled(a, ImVec2(a.x + width * std::clamp(fraction, 0.0f, 1.0f), b.y), color);
}

// Three at most: a stage with more has a crowd, not bosses.
void draw_bosses(const std::vector<boss::Bar>& bosses, float width, float y, bool en) {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    for (size_t i = 0; i < bosses.size() && i < 3; ++i) {
        std::string name = bosses[i].name.empty() ? (en ? "Boss" : "Jefe") : bosses[i].name;
        if (bosses[i].cutscene) name += en ? "  (in a cutscene)" : "  (en una cinemática)";
        const ImVec2 size = ImGui::CalcTextSize(name.c_str());
        text_shadowed(dl, ImVec2((width - size.x) / 2, y), IM_COL32_WHITE, name.c_str());
        draw_bar(dl, ImVec2(width / 2, y + size.y + 3), width * 0.3f, bosses[i].hp, kAccent);
        y += size.y + 16;
    }
}

void draw_remote_marker(ImDrawList* dl, const game::ScreenPoint& p, const HudData& d,
                        float distance) {
    const ImVec2 c(p.x, p.y);
    dl->AddCircleFilled(c, 7.0f, kShadow);
    dl->AddCircleFilled(c, 5.0f, kAccent);
    std::string name = d.peer_name.empty() ? (g_options.english ? "Player 2" : "Jugador 2") : d.peer_name;
    if (d.remote_talking) name += g_options.english ? "  (talking)" : "  (hablando)";
    const ImVec2 size = ImGui::CalcTextSize(name.c_str());
    text_shadowed(dl, ImVec2(c.x - size.x / 2, c.y - 28), IM_COL32_WHITE, name.c_str());
    if (d.remote->health_max > 0) {
        draw_bar(dl, ImVec2(c.x, c.y - 12), 70, d.remote->health / d.remote->health_max,
                 IM_COL32(90, 200, 90, 255));
    }
    if (d.remote_stamina >= 0.0f) draw_bar(dl, ImVec2(c.x, c.y - 6), 70, d.remote_stamina, IM_COL32(230, 190, 60, 255));
    char dist[32];
    std::snprintf(dist, sizeof dist, "%.0f m", distance);
    const ImVec2 ds = ImGui::CalcTextSize(dist);
    text_shadowed(dl, ImVec2(c.x - ds.x / 2, c.y + 10), IM_COL32(220, 220, 220, 255), dist);
}

// 0.5.88: the other player off screen (behind us, far to a side): an arrow on the
// screen edge pointing their way, with the distance.
void draw_edge_arrow(ImDrawList* dl, const edge_arrow::Arrow& a, float distance) {
    const float c = std::cos(a.angle), s = std::sin(a.angle);
    auto at = [&](float fwd, float side) { return ImVec2(a.x + c * fwd - s * side, a.y + s * fwd + c * side); };
    const ImVec2 tip = at(16, 0), l = at(-10, -11), r = at(-10, 11);
    dl->AddTriangleFilled(at(18, 0), at(-12, -13), at(-12, 13), kShadow);
    dl->AddTriangleFilled(tip, l, r, kAccent);
    char dist[32];
    std::snprintf(dist, sizeof dist, "%.0f m", distance);
    const ImVec2 ds = ImGui::CalcTextSize(dist);
    const ImVec2 back = at(-30, 0);
    text_shadowed(dl, ImVec2(back.x - ds.x / 2, back.y - ds.y / 2), IM_COL32(220, 220, 220, 255), dist);
}

// The revive button as the player knows it, drawn with lines: a letter of the small panel font is no help
// from a couch. r = half its height.
void draw_revive_button(ImDrawList* dl, ImVec2 c, float r, pad::Device device) {
    const auto line = [&](float x1, float y1, float x2, float y2, ImU32 color) {
        const ImVec2 a(c.x + x1 * r, c.y + y1 * r), b(c.x + x2 * r, c.y + y2 * r);
        dl->AddLine(a, b, color, r * 0.18f);
        dl->AddCircleFilled(a, r * 0.09f, color);  // round ends
        dl->AddCircleFilled(b, r * 0.09f, color);
    };
    switch (device) {
        case pad::Device::Xbox:
            dl->AddCircleFilled(c, r, IM_COL32(60, 150, 50, 255));
            line(-0.42f, 0.48f, 0, -0.52f, IM_COL32_WHITE);
            line(0, -0.52f, 0.42f, 0.48f, IM_COL32_WHITE);
            line(-0.27f, 0.15f, 0.27f, 0.15f, IM_COL32_WHITE);
            break;
        case pad::Device::PlayStation: {
            const ImU32 blue = IM_COL32(125, 178, 232, 255);
            dl->AddCircleFilled(c, r, IM_COL32(35, 38, 46, 255));
            line(-0.42f, -0.42f, 0.42f, 0.42f, blue);
            line(-0.42f, 0.42f, 0.42f, -0.42f, blue);
            break;
        }
        case pad::Device::Keyboard: {
            const ImU32 ink = IM_COL32(25, 25, 25, 255);
            const float half = r * 0.86f;  // its corners stay inside the ring
            dl->AddRectFilled(ImVec2(c.x - half, c.y - half), ImVec2(c.x + half, c.y + half), IM_COL32(235, 235, 235, 255), r * 0.22f);
            line(-0.27f, -0.46f, -0.27f, 0.46f, ink);
            line(-0.27f, -0.46f, 0.30f, -0.46f, ink);
            line(-0.27f, 0, 0.22f, 0, ink);
            line(-0.27f, 0.46f, 0.30f, 0.46f, ink);
            break;
        }
    }
}

void draw_revive(const RevivePrompt& p, float width, float height, bool en) {
    // The panel's font is made of pixels; this one stays sharp at any size.
    static ImFont* const font = ImGui::GetIO().Fonts->AddFontDefaultVector();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float u = height / 1080.0f;
    std::string text;
    if (p.in_reach) {
        text = (en ? "Hold to revive " : "Mantén para revivir a ") + p.name;
    } else {
        text = p.name + (en ? " is down" : " ha caído");
        if (p.distance_m >= 0) text += std::format("{}{:.0f} m", en ? ", " : ", a ", p.distance_m) + (en ? " away" : "");
    }
    float size = (p.in_reach ? 40.0f : 28.0f) * u;
    ImVec2 box = font->CalcTextSizeA(size, FLT_MAX, 0, text.c_str());
    if (box.x > width * 0.8f) {  // a very long name
        size *= width * 0.8f / box.x;
        box = font->CalcTextSizeA(size, FLT_MAX, 0, text.c_str());
    }
    const float ring = 50 * u, gap = 18 * u, middle = width / 2;
    const float top = height * 0.68f, text_y = p.in_reach ? top + gap + 2 * ring + 14 * u : top + gap;
    const float half = std::max(box.x / 2, p.in_reach ? ring : 0) + 1.6f * gap;
    dl->AddRectFilled(ImVec2(middle - half, top), ImVec2(middle + half, text_y + box.y + gap), IM_COL32(10, 10, 10, 200), 16 * u);
    dl->AddText(font, size, ImVec2(middle - box.x / 2, text_y), IM_COL32_WHITE, text.c_str());
    if (!p.in_reach) return;
    const ImVec2 c(middle, top + gap + ring);
    draw_revive_button(dl, c, 34 * u, input::last_device());
    dl->AddCircle(c, ring - 4 * u, IM_COL32(255, 255, 255, 70), 64, 8 * u);
    const float part = std::clamp(p.progress, 0.0f, 1.0f);
    if (part > 0) {
        constexpr float kTop = -1.5707963f, kTurn = 6.2831853f;
        dl->PathArcTo(c, ring - 4 * u, kTop, kTop + kTurn * part, 64);
        dl->PathStroke(IM_COL32(245, 200, 80, 255), 8 * u);
    }
}

}  // namespace

void hud_configure(const HudOptions& options) {
    std::lock_guard lock(g_mutex);
    g_options = options;
}

void hud_update(HudData data) {
    std::lock_guard lock(g_mutex);
    g_data = std::move(data);
}

void hud_notice(NoticeSlot slot, std::string text, bool warn, unsigned banner_ms, bool force_banner) {
    std::lock_guard lock(g_mutex);
    auto& n = g_notices[static_cast<int>(slot)];
    if (!force_banner && n.text == text && n.warn == warn) return;  // same message: keep its banner time
    n.text = std::move(text);
    n.warn = warn;
    n.since = GetTickCount64();
    n.banner_ms = banner_ms;
}

void hud_set_bosses(std::vector<boss::Bar> bosses) {
    std::lock_guard lock(g_mutex);
    g_bosses = std::move(bosses);
}

void hud_revive(std::optional<RevivePrompt> prompt) {
    std::lock_guard lock(g_mutex);
    g_revive = std::move(prompt);
    g_revive_since = GetTickCount64();
}

void hud_draw(float width, float height) {
    static std::optional<bool> f8_choice;  // unset: shown when the launcher started us, or the friend is here
    static bool f8_was_down = false;
    static game::CameraReader camera;
    static bool camera_init = false;
    static ULONGLONG last_diag = 0;

    Notice notices[kNoticeSlots];
    std::optional<RevivePrompt> revive;
    bool english = true;
    {
        std::lock_guard lock(g_mutex);
        for (int i = 0; i < kNoticeSlots; ++i) notices[i] = g_notices[i];
        if (GetTickCount64() - g_revive_since <= kRevivePromptMs) revive = g_revive;
        english = g_options.english;
    }
    const float below = draw_notice_banners(notices, width);
    if (revive) draw_revive(*revive, width, height, english);

    HudData d;
    HudOptions opt;
    std::vector<boss::Bar> bosses;
    {
        std::lock_guard lock(g_mutex);
        d = g_data;
        opt = g_options;
        bosses = g_bosses;
    }
    const bool usual = opt.by_launcher || d.connected;
    const bool f8_down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (f8_down && !f8_was_down) f8_choice = !f8_choice.value_or(usual);
    f8_was_down = f8_down;
    if (!f8_choice.value_or(usual)) return;

    draw_bosses(bosses, width, below, opt.english);
    if (!camera_init) {
        camera.init();
        camera_init = true;
    }
    const auto cam = camera.read();

    // Is the camera position stored in world space or relative to the map
    // chunk like the player's physics position? Whichever is closer to us.
    std::optional<proto::Vec3> cam_world;
    bool cam_is_local = false;
    if (cam && d.local) {
        const float to_world = math::length(math::sub(cam->position, d.local->position));
        const float to_local = math::length(math::sub(cam->position, d.local->local_position));
        cam_is_local = to_local < to_world;
        cam_world = cam_is_local ? math::add(cam->position, d.local->chunk_origin) : cam->position;
    }

    // ---- status panel
    ImGui::SetNextWindowPos(ImVec2(20, 20));
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("CrimsonTogether", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::TextColored(ImVec4(0.9f, 0.3f, 0.25f, 1), "Crimson Together %s", CDMP_VERSION);
    ImGui::SameLine();
    ImGui::TextDisabled("[F8]");
    const bool en = opt.english;
    {
        // Keys, grouped (0.5.74): one long line ran off the screen.
        const int vk = opt.voice_key;
        const std::string talk = vk == 0          ? std::string()
                                 : vk == VK_XBUTTON1 ? std::string(en ? ", hold Mouse 4 = talk" : ", Raton 4 = hablar")
                                 : vk == VK_XBUTTON2 ? std::string(en ? ", hold Mouse 5 = talk" : ", Raton 5 = hablar")
                                 : vk == VK_CAPITAL  ? std::string(en ? ", hold Caps Lock = talk" : ", Bloq Mayus = hablar")
                                                     : (en ? std::format(", hold key {} = talk", vk) : std::format(", tecla {} = hablar", vk));
        ImGui::TextDisabled("%s", (std::string(en ? "Chat: Ctrl+1..4 messages, Ctrl+5 ping" : "Chat: Ctrl+1..4 mensajes, Ctrl+5 marcar") + talk).c_str());
        ImGui::TextDisabled(en ? "Games: Ctrl+6 race, Ctrl+7 rock-paper-scissors, Ctrl+8 hunt, Ctrl+9 hide & seek"
                               : "Juegos: Ctrl+6 carrera, Ctrl+7 piedra-papel-tijera, Ctrl+8 caza, Ctrl+9 escondite");
        ImGui::TextDisabled(en ? "       Ctrl+- duel, Ctrl+= fishing, Ctrl+0 stop the game"
                               : "        Ctrl+- duelo, Ctrl+= pesca, Ctrl+0 parar el juego");
        ImGui::TextDisabled(en ? "Partner down: stand by them and hold E, or A / cross on a controller"
                               : "Companero caido: junto a el, manten E, o A / equis en el mando");
        ImGui::TextDisabled(en ? "Items: throw one away next to your friend to offer it, Ctrl+Backspace = take theirs"
                               : "Objetos: tira uno junto a tu amigo para ofrecerlo, Ctrl+Retroceso = coger el suyo");
    }
    for (const auto& n : notices) {
        // An offer that ran out cannot be taken, and what the Chat line says is soon no longer so.
        const auto slot = static_cast<NoticeSlot>(&n - notices);
        const bool passes = slot == NoticeSlot::Item || slot == NoticeSlot::Chat;
        if (slot == NoticeSlot::Subtitle) continue;  // too long for the panel, and gone in seconds
        if (n.text.empty() || (passes && GetTickCount64() - n.since > n.banner_ms)) continue;
        ImGui::TextColored(n.warn ? ImVec4(1, 0.7f, 0.25f, 1) : ImVec4(0.45f, 0.85f, 0.55f, 1), "%s", n.text.c_str());
    }
    if (d.connected) {
        ImGui::Text(en ? "Network: connected to '%s' (%.1f ms)" : "Red: conectado a '%s' (%.1f ms)",
                    d.peer_name.c_str(), d.rtt_ms);
    } else {
        ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1),
                           en ? "Network: looking for the other player..." : "Red: buscando al otro jugador...");
        // 0.5.44: the relay's reason, so a guest in a room nobody hosts knows why it waits.
        const auto st = static_cast<net::relay::Status>(d.relay_status);
        const char* advice = st == net::relay::Status::NoHost && d.relay_other_guests > 0
                                 ? net::relay::waiting_guests_advice(en)
                                 : net::relay::status_advice(st, en);
        // 0.5.101: wrapped - the window auto-resizes, so a long advice line stretched it across the screen.
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 32.0f);
        if (advice[0]) ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), "%s", advice);
        if (st == net::relay::Status::NoHost && d.relay_other_guests == 0 &&
            d.relay_alone_min >= static_cast<int>(net::relay::kAloneAdviceMin)) {
            ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "%s", net::relay::alone_guest_advice(en));
        }
        if (d.host_silent) {
            ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), "%s",
                               en ? "Your friend's game does not answer, probably because you have different mod versions: install "
                                    "the same Crimson Together build on both PCs, then restart the game."
                                  : "El juego de tu amigo no responde, seguramente porque tenéis versiones distintas del mod: "
                                    "instalad la misma versión de Crimson Together en los dos PC y reiniciad el juego.");
        }
        ImGui::PopTextWrapPos();
    }
    if (!d.peer_problem.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 32.0f);
        if (!d.other_version) {
            // A full room, a kick, a ban: in English from the session.
            ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), "%s", d.peer_problem.c_str());
        } else {
            ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), "%s",
                               en ? "Different mod versions: install the same Crimson Together build on both PCs, then restart "
                                    "the game."
                                  : "Versiones distintas del mod: instalad la misma versión de Crimson Together en los dos PC "
                                    "y reiniciad el juego.");
        }
        ImGui::PopTextWrapPos();
    }
    if (d.local) {
        ImGui::Text(en ? "You: HP %.0f/%.0f  Stamina %.0f/%.0f" : "Tú: HP %.0f/%.0f  Stamina %.0f/%.0f",
                    d.local->health, d.local->health_max, d.local->stamina, d.local->stamina_max);
    } else {
        ImGui::TextDisabled(en ? "You: %s" : "Tú: %s", d.local_status.c_str());
    }
    float remote_distance = 0;
    if (d.remote && d.local) {
        remote_distance = math::length(math::sub(d.remote->pos, d.local->position));
        if (d.hide_remote_marker) {  // hide and seek, or another area: no distance either
            ImGui::Text(en ? "Other player: HP %.0f/%.0f" : "Otro jugador: HP %.0f/%.0f", d.remote->health, d.remote->health_max);
        } else {
            ImGui::Text(en ? "Other player: HP %.0f/%.0f  %.0f m away" : "Otro jugador: HP %.0f/%.0f  a %.0f m",
                        d.remote->health, d.remote->health_max, remote_distance);
        }
    }
    if (!d.peer_loading.empty()) {
        ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), en ? "%s is loading..." : "%s está cargando...",
                           d.peer_loading.c_str());
    }
    if (!d.enemy_zone.empty()) ImGui::TextColored(ImVec4(0.75f, 0.85f, 1, 1), "%s", d.enemy_zone.c_str());
    if (!d.traffic.empty()) ImGui::TextDisabled("%s", d.traffic.c_str());
    for (const auto& line : d.traffic_top) ImGui::TextDisabled("  %s", line.c_str());
    if (!cam) ImGui::TextDisabled(en ? "Camera: %s" : "Cámara: %s", camera.last_failure().c_str());
    ImGui::End();

    // ---- world markers
    if (!cam || !cam_world) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    // Their position comes 20 times a second: drawn as it comes, the name shakes above a character that moves
    // smoothly. It glides there instead, a few hundredths of a second behind; over 5 m (a teleport) at once.
    static std::optional<proto::Vec3> tag;
    if (!d.remote) tag.reset();
    if (d.remote) {
        const proto::Vec3 way = tag ? math::sub(d.remote->pos, *tag) : proto::Vec3{};
        if (tag && math::length(way) <= 5.0f) {
            const float part = 1.0f - std::exp(-ImGui::GetIO().DeltaTime / 0.05f);
            tag = math::add(*tag, {way.x * part, way.y * part, way.z * part});
        } else {
            tag = d.remote->pos;
        }
        const proto::Vec3 head{tag->x, tag->y + kHeadHeight, tag->z};
        const proto::Vec3 rel = math::sub(head, *cam_world);
        const auto arrow = edge_arrow::place(math::dot(rel, cam->right), math::dot(rel, cam->up),
                                             math::dot(rel, cam->forward), cam->p00, cam->p11, width, height);
        if (d.hide_remote_marker) {
        } else if (arrow) {
            if (d.local && remote_distance > 8.0f) draw_edge_arrow(dl, *arrow, remote_distance);  // closer: right behind the camera
        } else if (auto p = game::project(*cam, *cam_world, head, width, height)) {
            draw_remote_marker(dl, *p, d, remote_distance);
        }
    }

    std::optional<game::ScreenPoint> self;
    if (d.local) {
        const proto::Vec3 chest{d.local->position.x, d.local->position.y + 1.2f,
                                d.local->position.z};
        self = game::project(*cam, *cam_world, chest, width, height);
        if (opt.self_marker && self) {
            const ImVec2 c(self->x, self->y);
            dl->AddLine(ImVec2(c.x - 8, c.y), ImVec2(c.x + 8, c.y), IM_COL32(80, 220, 255, 255), 2);
            dl->AddLine(ImVec2(c.x, c.y - 8), ImVec2(c.x, c.y + 8), IM_COL32(80, 220, 255, 255), 2);
        }
    }

    // Numbers that let us verify the projection from the log alone: in third
    // person our own chest should land near the horizontal centre.
    const ULONGLONG now = GetTickCount64();
    if (now - last_diag >= 5000 && d.local) {
        last_diag = now;
        const auto st = status();
        log::info("Overlay diag: frames {} | cam {} space, axes {} | cam->player {:.2f} m | "
                  "self on screen {} | fov {:.1f} deg",
                  st.frames_drawn, cam_is_local ? "chunk-local" : "world",
                  cam->axes_from_view ? "from view matrix" : "fallback (cross)",
                  math::length(math::sub(*cam_world, d.local->position)),
                  self ? std::format("({:.0f}, {:.0f}) of {:.0f}x{:.0f}, depth {:.2f}", self->x,
                                     self->y, width, height, self->depth)
                       : std::string("behind camera"),
                  2.0f * std::atan(1.0f / cam->p11) * 57.2958f);
    }
}

}  // namespace cdmp::render
