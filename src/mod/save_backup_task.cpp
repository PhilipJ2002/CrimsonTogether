#include "mod/save_backup_task.h"

#include <windows.h>

#include <atomic>
#include <exception>
#include <filesystem>
#include <string>

#include "common/save_backup.h"
#include "mod/log.h"

namespace cdmp {
namespace {

std::atomic<SaveBackupState> g_state{SaveBackupState::NotStarted};
bool g_sharing = false;  // set before the thread starts

DWORD WINAPI backup_thread(LPVOID module) {
    bool done = false;
    try {
        wchar_t local[MAX_PATH * 2] = {};
        const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH * 2);
        if (n == 0 || n >= MAX_PATH * 2) {
            log::warn("Save backup: %LOCALAPPDATA% is not set; no backup made");
        } else {
            const std::filesystem::path cd = std::filesystem::path(local) / L"Pearl Abyss" / L"CD";
            SYSTEMTIME t{};
            GetLocalTime(&t);
            const std::string stamp = save_backup::stamp(t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
            const ULONGLONG t0 = GetTickCount64();
            const auto r = save_backup::run(cd / L"save", cd / L"save_crimson_together_backups", stamp, g_sharing);
            using S = save_backup::Result::Status;
            switch (r.status) {
                case S::Done:
                    done = true;
                    log::info("Save backup: your save folder was copied to save_crimson_together_backups\\{} and compared ({} files, "
                              "{} KB, {} ms; {} older backup(s) removed, the newest {} kept)",
                              r.name, r.files, r.bytes / 1024, GetTickCount64() - t0, r.removed.size(),
                              save_backup::kKeep);
                    if (save_backup::is_before_sharing_name(r.name)) {
                        log::info("Save backup: {} is your save before quests and boss fights were shared; it is never "
                                  "removed",
                                  r.name);
                    }
                    break;
                case S::NoSave:
                    log::warn("Save backup: NOT made: no save (*.save) in %LOCALAPPDATA%\\Pearl Abyss\\CD\\save (a new "
                              "game, or your saves are somewhere else)");
                    break;
                case S::TooBig:
                    log::warn("Save backup: the save folder is {} MB, more than expected; skipped (back it up by hand)",
                              r.bytes / (1024 * 1024));
                    break;
                case S::Failed:
                    log::warn("Save backup FAILED {} times: {} (back up %LOCALAPPDATA%\\Pearl Abyss\\CD\\save by hand)",
                              save_backup::kTries, r.error);
                    break;
            }
        }
    } catch (const std::exception& e) {
        log::warn("Save backup FAILED: {}", e.what());
    } catch (...) {
        log::warn("Save backup FAILED (unknown error)");
    }
    g_state = done ? SaveBackupState::Done : SaveBackupState::Failed;
    // The thread holds a reference to the mod, so a test host that unloads it
    // waits for the copy to end instead of running freed code.
    FreeLibraryAndExitThread(static_cast<HMODULE>(module), 0);
}

}  // namespace

SaveBackupState save_backup_state() { return g_state; }

void save_backup_start_once(bool sharing) {
    auto expected = SaveBackupState::NotStarted;
    if (!g_state.compare_exchange_strong(expected, SaveBackupState::Running)) return;
    g_sharing = sharing;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&backup_thread),
                            &self)) {
        g_state = SaveBackupState::Failed;
        log::warn("Save backup: could not start (no module reference)");
        return;
    }
    HANDLE th = CreateThread(nullptr, 0, backup_thread, self, 0, nullptr);
    if (!th) {
        FreeLibrary(self);
        g_state = SaveBackupState::Failed;
        log::warn("Save backup: could not start its thread");
        return;
    }
    SetThreadPriority(th, THREAD_PRIORITY_BELOW_NORMAL);
    CloseHandle(th);
    log::info("Save backup: copying your save folder before co-op starts (in the background)");
}

}  // namespace cdmp
