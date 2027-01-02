#pragma once
// Copy of the game's save folder before co-op touches anything
// ([coop] save_backup=1 or share_story=1): %LOCALAPPDATA%\Pearl Abyss\CD\save
// is copied to ...\CD\save_crimson_together_backups\<yyyymmdd-hhmmss>\ and only the newest
// kKeep backups stay. One made as sharing (share_story) begins is called
// before-sharing-<yyyymmdd-hhmmss> and stays for good: what shared quests did
// to a save may be noticed many sessions later. That is the first one, the
// first after co-op without sharing, and one with a save slot that is in none
// of them yet.
// The copy goes to "<name>.partial" first and is renamed once every file in it
// was compared with the save folder, so a copy cut short (the game closed, the
// disk full) or made while the game was saving never counts as a backup, and
// is removed on the next run. Only folders named like ours are ever deleted.
// No game: paths are passed in, so it is unit-tested on a temporary folder.
// The mod runs it on a worker thread (save_backup_task).

#include <windows.h>
#include <winioctl.h>
#undef near  // ordinary names in our code and tests
#undef far

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace cdmp::save_backup {

inline constexpr size_t kKeep = 5;
inline constexpr int kTries = 5;
inline constexpr uint64_t kMinBytes = 1024;        // a *.save file of less is no save
inline constexpr uint64_t kMaxBytes = 4ull << 30;  // a save folder bigger than this is not ours to copy
inline constexpr std::string_view kPartial = ".partial";
inline constexpr std::string_view kBeforeSharing = "before-sharing-";
inline constexpr std::string_view kNotShared = "not-shared";  // a hidden file: the last session was without sharing

// "20261130-153000" or, for a second backup in the same second, "20261130-153000-2".
inline std::string stamp(int year, int month, int day, int hour, int minute, int second) {
    char b[32];
    std::snprintf(b, sizeof b, "%04d%02d%02d-%02d%02d%02d", year, month, day, hour, minute, second);
    return b;
}

inline bool is_backup_name(std::string_view n) {
    if (n.size() < 15) return false;
    for (size_t i = 0; i < 15; ++i) {
        if (i == 8 ? n[i] != '-' : (n[i] < '0' || n[i] > '9')) return false;
    }
    if (n.size() == 15) return true;
    if (n[15] != '-' || n.size() == 16 || n.size() > 19) return false;
    return std::all_of(n.begin() + 16, n.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// The copy that stays for good: not a backup name, so to_remove never picks it.
inline bool is_before_sharing_name(std::string_view n) {
    return n.starts_with(kBeforeSharing) && is_backup_name(n.substr(kBeforeSharing.size()));
}

// Which of these backup names to delete so that the newest `keep` stay. One dated after `now` was made
// while the clock was wrong: it goes first, or it would push out every new one from now on.
// Names that are not ours are never in the result.
inline std::vector<std::string> to_remove(std::vector<std::string> names, size_t keep, const std::string& now) {
    std::erase_if(names, [](const std::string& n) { return !is_backup_name(n); });
    // Newest first; "-2" after its base name, as it was made later.
    std::sort(names.begin(), names.end(), [&](const std::string& a, const std::string& b) {
        const auto base_a = a.substr(0, 15), base_b = b.substr(0, 15);
        if ((base_a > now) != (base_b > now)) return base_b > now;
        if (base_a != base_b) return base_a > base_b;
        const int na = a.size() > 16 ? std::stoi(a.substr(16)) : 1;
        const int nb = b.size() > 16 ? std::stoi(b.substr(16)) : 1;
        return na > nb;
    });
    if (names.size() <= keep) return {};
    return {names.begin() + static_cast<ptrdiff_t>(keep), names.end()};
}

struct Result {
    enum class Status { Done, NoSave, TooBig, Failed };
    Status status = Status::Failed;
    std::string name;  // the backup folder's name
    uint64_t files = 0, bytes = 0;
    std::vector<std::string> removed;  // older backups deleted
    std::string error;
};

namespace detail {
namespace fs = std::filesystem;

inline std::string to_utf8(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

inline std::string last_error() { return std::system_category().message(static_cast<int>(GetLastError())); }

// The folders in root. A link is not one of ours (we never make any), so it is left alone.
inline std::vector<std::string> folders(const fs::path& root) {
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code se;
        if (it->symlink_status(se).type() == fs::file_type::directory) names.push_back(to_utf8(it->path().filename()));
    }
    return names;
}

// What is in a folder: path inside it -> size, or kFolder. Links are followed, as the game does;
// one that leads nowhere or in circles is an error.
using Items = std::map<fs::path, uint64_t>;
inline constexpr uint64_t kFolder = UINT64_MAX;

inline Items list(const fs::path& dir, std::string& error) {
    Items items;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::follow_directory_symlink, ec), end;
         !ec && it != end; it.increment(ec)) {
        const fs::path name = it->path().lexically_relative(dir);
        const bool folder = it->is_directory(ec);
        // Asked by path: the listing shows an old size while the game has the file open.
        const uint64_t size = ec || folder ? kFolder : fs::file_size(it->path(), ec);
        if (ec) {
            error = to_utf8(name) + ": ";
            break;
        }
        items[name] = size;
    }
    if (ec) error += ec.message();
    return items;
}

struct File {
    HANDLE h;
    File(const fs::path& p, DWORD access, DWORD how, DWORD flags = 0)
        : h(CreateFileW(p.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, how, flags,
                        nullptr)) {}
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() {
        if (ok()) CloseHandle(h);
    }
    bool ok() const { return h != INVALID_HANDLE_VALUE; }
};

// While we read a save: whoever needs that file for himself waits until we let go (an oplock) instead
// of getting an error. Where the disk knows no oplocks we do without.
// shortcut: whoever comes in the instant between our open and take() still gets the error; open with
// FILE_OPEN_REQUIRING_OPLOCK (NtCreateFile) if the game is ever seen to.
struct Lock {
    const File file;
    OVERLAPPED wanted{};  // completes when somebody waits for us
    REQUEST_OPLOCK_INPUT_BUFFER ask{REQUEST_OPLOCK_CURRENT_VERSION, sizeof ask,
                                    OPLOCK_LEVEL_CACHE_READ | OPLOCK_LEVEL_CACHE_HANDLE,
                                    REQUEST_OPLOCK_INPUT_FLAG_REQUEST};
    REQUEST_OPLOCK_OUTPUT_BUFFER answer{REQUEST_OPLOCK_CURRENT_VERSION, sizeof answer};
    bool held = false;
    explicit Lock(const fs::path& p) : file(p, FILE_READ_ATTRIBUTES, OPEN_EXISTING, FILE_FLAG_OVERLAPPED) {}
    void take() {
        held = !DeviceIoControl(file.h, FSCTL_REQUEST_OPLOCK, &ask, sizeof ask, &answer, sizeof answer, nullptr,
                                &wanted) &&
               GetLastError() == ERROR_IO_PENDING;
    }
    bool is_wanted() const { return held && HasOverlappedIoCompleted(&wanted); }
    ~Lock() {
        if (!held) return;
        CancelIoEx(file.h, &wanted);
        DWORD n = 0;
        GetOverlappedResult(file.h, &wanted, &n, TRUE);  // Windows writes into this object until then
    }
};

// Copies a save file, or with `check` compares it with the copy made before. "" or what went wrong.
// The game may save or load at any moment and must never get an error because of us, as it does from
// CopyFile (so from std::filesystem::copy too): we share everything, and where that is not enough (it
// wants the file for itself, or renames a new one over it) it waits for our Lock.
inline std::string copy_file(const fs::path& from, const fs::path& to, bool check) {
    constexpr DWORD kChunk = 1 << 20;
    std::vector<char> a(kChunk), b(check ? kChunk : 0);
    FILE_BASIC_INFO info{};  // times and attributes, for the copy
    const File out(to, check ? GENERIC_READ : GENERIC_WRITE, check ? OPEN_EXISTING : CREATE_NEW);
    if (!out.ok()) return last_error();
    {
        Lock lock(from);
        const File in(from, GENERIC_READ, OPEN_EXISTING);  // closed before the lock is
        if (!in.ok()) return last_error();
        lock.take();  // not before `in` is open: that would be us waiting for ourselves
        for (DWORD n = 1, m = 0; n != 0;) {
            if (lock.is_wanted()) return "the game is using it";
            if (!ReadFile(in.h, a.data(), kChunk, &n, nullptr)) return last_error();
            if (!(check ? ReadFile(out.h, b.data(), kChunk, &m, nullptr) : WriteFile(out.h, a.data(), n, &m, nullptr))) {
                return last_error();
            }
            if (n != m || (check && std::memcmp(a.data(), b.data(), n) != 0)) return "it changed meanwhile";
        }
        GetFileInformationByHandleEx(in.h, FileBasicInfo, &info, sizeof info);
    }
    if (check) return {};
    SetFileInformationByHandle(out.h, FileBasicInfo, &info, sizeof info);
    // Onto the disk itself: a copy that is still in memory goes with the power.
    return FlushFileBuffers(out.h) ? std::string() : last_error();
}

// Copies what is in one folder into another, or with `check` compares them. "" or what went wrong.
inline std::string copy_items(const Items& items, const fs::path& from, const fs::path& to, bool check) {
    for (const auto& [name, size] : items) {
        std::string error;
        if (size != kFolder) {
            error = copy_file(from / name, to / name, check);
        } else if (!check && !CreateDirectoryW((to / name).c_str(), nullptr)) {
            error = last_error();
        }
        if (!error.empty()) return to_utf8(name) + ": " + error;
    }
    return {};
}

// One try of run() below.
inline Result attempt(const fs::path& save_dir, const fs::path& root, const std::string& stamp_name, bool sharing,
                      const std::function<void()>& wait, size_t keep, uint64_t max_bytes) {
    Result r;
    std::error_code ec;
    Items items;
    if (fs::is_directory(save_dir, ec)) items = list(save_dir, r.error);
    if (!r.error.empty()) return r;
    // The game's saves are called save.save (docs/research/pendiente-rango-claves.md 2.6). Other files
    // alone are a new player's folder, or one the game does not use.
    const auto saves = [](const Items& in) {
        std::set<fs::path> names;
        for (const auto& [name, size] : in) {
            if (size != kFolder && size >= kMinBytes && name.extension() == ".save") names.insert(name);
        }
        return names;
    };
    for (const auto& [name, size] : items) {
        if (size != kFolder) ++r.files, r.bytes += size;
    }
    const auto ours = saves(items);
    if (ours.empty()) {
        r.status = Result::Status::NoSave;
        return r;
    }
    // Our copy must never take the room the game needs to save.
    if (const auto disk = fs::space(root.parent_path(), ec); !ec && disk.available / 2 < r.bytes) {
        r.error = "the disk is almost full";
        return r;
    }
    if (r.bytes > max_bytes) {
        r.status = Result::Status::TooBig;
        return r;
    }
    fs::create_directories(root, ec);
    if (ec) {
        r.error = "cannot create " + to_utf8(root) + ": " + ec.message();
        return r;
    }
    const fs::path not_shared = root / kNotShared;
    if (!sharing) File(not_shared, GENERIC_WRITE, CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN);
    // shortcut: a slot first used while sharing is new here too, which costs a copy more; until the mod notes which
    // slots were played shared.
    std::set<fs::path> kept;
    for (const auto& n : folders(root)) {
        const std::string_view whole = std::string_view(n).substr(0, n.size() - std::min(n.size(), kPartial.size()));
        if (n.ends_with(kPartial) && (is_backup_name(whole) || is_before_sharing_name(whole))) {
            fs::remove_all(root / n, ec);  // left by a copy cut short
        } else if (is_before_sharing_name(n)) {
            std::string unread;  // then it does not count
            kept.merge(saves(list(root / n, unread)));
        }
    }
    const bool anew = fs::exists(not_shared, ec) || !std::includes(kept.begin(), kept.end(), ours.begin(), ours.end());
    const std::string base = sharing && anew ? std::string(kBeforeSharing) + stamp_name : stamp_name;
    r.name = base;
    fs::path partial = root / (r.name + std::string(kPartial));
    // The .partial may be there too: a try that another program is still looking into, or not even ours.
    for (int n = 2; (fs::exists(root / r.name, ec) || fs::exists(partial, ec)) && n < 100; ++n) {
        r.name = base + "-" + std::to_string(n);
        partial = root / (r.name + std::string(kPartial));
    }
    r.error = CreateDirectoryW(partial.c_str(), nullptr) ? copy_items(items, save_dir, partial, false) : last_error();
    if (r.error.empty()) {
        wait();
        if (list(save_dir, r.error) != items && r.error.empty()) r.error = "the game saved meanwhile";
    }
    if (r.error.empty()) r.error = copy_items(items, save_dir, partial, true);
    if (r.error.empty()) {
        fs::rename(partial, root / r.name, ec);
        if (ec) r.error = ec.message();
    }
    if (!r.error.empty()) {
        fs::remove_all(partial, ec);
        return r;
    }
    r.status = Result::Status::Done;
    if (sharing) fs::remove(not_shared, ec);
    for (const auto& old : to_remove(folders(root), keep, stamp_name)) {  // the one just made is the newest
        // Renamed first: one that cannot be deleted to the end must not look like a whole backup.
        const fs::path gone = root / (old + std::string(kPartial));
        fs::rename(root / old, gone, ec);
        if (ec) continue;  // in use: next time
        fs::remove_all(gone, ec);
        r.removed.push_back(old);
    }
    return r;
}
}  // namespace detail

// shortcut: a save the game leaves half written for longer than this is copied like that; a longer
// pause if the game ever refuses a restored copy.
inline void pause() { std::this_thread::sleep_for(std::chrono::seconds(2)); }

// Copies save_dir into root/<stamp> (when `sharing` begins: root/before-sharing-<stamp>), then
// trims root to the newest `keep`. Done means that every file is in the copy, byte for byte, and that
// nothing in save_dir changed until `wait` had passed (a save being written shows as a change). If not,
// it tries again after another `wait`, kTries times in all; what fails leaves nothing behind.
inline Result run(const std::filesystem::path& save_dir, const std::filesystem::path& root,
                  const std::string& stamp_name, bool sharing, const std::function<void()>& wait = pause,
                  size_t keep = kKeep, uint64_t max_bytes = kMaxBytes) {
    Result r;
    for (int n = 0; n < kTries; ++n) {
        if (n > 0) wait();
        r = detail::attempt(save_dir, root, stamp_name, sharing, wait, keep, max_bytes);
        // No save is tried again too: the game may be just replacing its only one.
        if (r.status == Result::Status::Done || r.status == Result::Status::TooBig) break;
    }
    return r;
}

}  // namespace cdmp::save_backup
