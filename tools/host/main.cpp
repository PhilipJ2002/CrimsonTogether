// cdmp_host.exe - loads CrimsonTogether.asi into a plain process (no game) so the
// mod's startup, config, logging and networking can be tested anywhere.
//
//   cdmp_host <path\to\CrimsonTogether.asi> [seconds=6]
//
// The mod writes CrimsonTogether.log / CrimsonTogether.ini next to the .asi, exactly as in game.

#include <windows.h>

#include <cstdio>
#include <cstdlib>

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::printf("Usage: cdmp_host <path\\to\\CrimsonTogether.asi> [seconds]\n");
        return 2;
    }
    const int seconds = argc >= 3 ? _wtoi(argv[2]) : 6;

    // The mod refuses to start in any process but the game unless this is set.
    SetEnvironmentVariableW(L"CRIMSON_TOGETHER_TEST_HOST", L"1");

    HMODULE mod = LoadLibraryW(argv[1]);
    if (!mod) {
        std::printf("LoadLibrary failed (error %lu)\n", GetLastError());
        return 1;
    }
    std::printf("Loaded mod, running for %d s...\n", seconds);
    Sleep(static_cast<DWORD>(seconds) * 1000);

    using ShutdownFn = void (*)();
    auto shutdown = reinterpret_cast<ShutdownFn>(GetProcAddress(mod, "crimson_together_shutdown"));
    if (!shutdown) {
        std::printf("crimson_together_shutdown export missing\n");
        return 1;
    }
    shutdown();
    FreeLibrary(mod);
    std::printf("Mod stopped and unloaded cleanly\n");
    return 0;
}
