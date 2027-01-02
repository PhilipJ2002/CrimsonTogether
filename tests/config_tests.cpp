// The settings a player starts with (config.cpp's own CrimsonTogether.ini, a file without the keys, and the kit's files):
// what is new stays off until the player turns it on, and the version named must be ours.
#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "mod/config.h"

namespace fs = std::filesystem;
static int g_failures = 0;

#define CHECK(cond, file)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::printf("FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #cond, (file).c_str());   \
            ++g_failures;                                                                      \
        }                                                                                      \
    } while (0)

static cdmp::Config check(const fs::path& ini) {
    const cdmp::Config c = cdmp::load_config(ini.wstring());
    const std::string file = ini.string();
    CHECK(!c.coop_share_story, file);
    CHECK(!c.coop_gift_log, file);  // only when asked for
    CHECK(c.coop_horse_wanted, file);  // the same as in the launcher
    CHECK(!c.coop_other_characters, file);  // off: never tried in the game
    CHECK(!c.coop_ride_fix, file);          // the same
    CHECK(!c.coop_finish_push, file);       // the same
    CHECK(!c.coop_guest_hit_collision, file);  // the same
    CHECK(!c.coop_show_bag, file);          // the same
    return c;
}

int main() {
    const fs::path dir = fs::temp_directory_path() / ("CrimsonTogether_config_tests_" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(dir);
    check(dir / "written.ini");  // not there yet: load_config writes its own
    CHECK(fs::file_size(dir / "written.ini") > 1000, dir.string());
    // A file from before the public list, the live log and the updates went: their keys count for nothing.
    std::ofstream(dir / "old.ini") << "[net]\nenabled=1\n[relay]\npublic=1\npublic_name=x\nserver=h:1\n"
                                      "[report]\nlive_log=1\nfreeze_watch=0\n[update]\nauto=1\n";
    const cdmp::Config old = check(dir / "old.ini");
    CHECK(old.net_enabled && old.relay_server == "h:1" && !old.report_freeze_watch, dir.string());
    fs::remove_all(dir);

    for (const char* kit : {"public", "coop"}) {
        for (const char* role : {"anfitrion", "invitado"}) {
            const fs::path ini = fs::path(CDMP_SOURCE_DIR) / "kit" / kit / (std::string("CrimsonTogether.ini.") + role);
            const cdmp::Config c = check(ini);
            const std::string file = ini.string();
            CHECK(c.coop_enabled && c.net_transport_steam, file);
            CHECK(c.net_role_host == (std::string(role) == "anfitrion"), file);
            CHECK(c.voice_enabled && c.voice_ptt_key == VK_XBUTTON1, file);
            CHECK(!c.coop_suppress_people, file);  // off: never tried in the game
            CHECK(!c.coop_relay_knocks, file);     // the same
            CHECK(!c.coop_copy_poses, file);       // off: never tried in the game
            CHECK(!c.coop_share_bosses, file);     // off: it can take a boss past a phase it is immune in
            std::string first;
            std::ifstream in(ini);
            std::getline(in, first);
            CHECK(first.starts_with("; Crimson Together " CDMP_VERSION " "), file);
        }
    }
    if (!g_failures) std::puts("config: all checks passed");
    return g_failures ? 1 : 0;
}
