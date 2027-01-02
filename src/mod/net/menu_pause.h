#pragma once
// [coop] no_menu_pause (0.5.70, on by default since 0.5.71): while co-op is connected the
// game does not freeze when we open a menu (inventory, map, skills). Menus
// slow the world through the UI time scale (the first open view's timeScale,
// game function at kUiTimeScale), which the frame's dt is multiplied by: our
// world stood still while the other player's ran on, so their copy and our
// enemies froze for them. With this on, that scale stays 1 while connected.
// Gameplay slow motion takes another path and is untouched.
// Idea: Seamless Co-op Together's research (ui_pause_logic.h, build 2976),
// ported to 4014 by its function head.
//
// That function runs in every frame on the game's UI thread, right before the
// UI's own update: the one place where the mod can safely look at the game's
// death screen and call what its buttons call (revive.h decides when).

#include <string>

#include "common/revive.h"

namespace cdmp::net {

// Once; false when the function is not recognised. keep_world = [coop] no_menu_pause; the death scene is always read.
bool menu_pause_install(bool keep_world);
void menu_pause_set_active(bool on);   // co-op connected
bool menu_pause_installed();
bool menu_open();                      // one that slows the world (inventory, map...), kept running or not. Any thread

// Our own player's death as the game shows it, read every 100 ms; !valid when that is longer than a second ago or
// our character cannot be read. Any thread.
revive::Scene death_scene();
// Respawn or CloseScreen, done in the game's next frame if it still applies there. Any thread.
void death_scene_ask(revive::Rescue::Act act);
// Ends the stage "Dead" in our own client if one still runs (true = asked for). Network thread.
bool death_scene_end();
// Everything read about it, as one log line.
std::string death_scene_diag();

}  // namespace cdmp::net
