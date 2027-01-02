#pragma once
// The gift journal: what either side of a gift of gear must still know when its
// game closed or crashed (item_offer.h, message v2). Nothing writes it yet.
//
// A record is appended and on disk before each step that cannot be taken back.
// The two saves cannot change together, so a step only counts once a save of
// ours was written after it, and where that cannot be told the item may be
// lost, never doubled. Times are FILETIMEs, as a save file's write time is.
//
// File: records of u32 checksum of the rest | u8 step | u8 has item | u64 id |
// u64 time | the 393 byte item value if it has one. Unit-tested.

#include <windows.h>
#undef near  // ordinary names in our code and tests
#undef far

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <system_error>
#include <vector>

#include "common/item_offer.h"

namespace cdmp::gift_journal {

using item_offer::Bytes;
using item_offer::Span;

enum class Step : uint8_t {
    // ours to give
    Removing = 1,  // (item) our game is about to take it out of the bag
    Removed = 2,   // our server said it is out: a save has to hold that
    Granted = 3,   // a save does: the other player is told to make it
    // ours to make: a gift, or one of our own that they refused
    Held = 4,    // (item) written down
    Making = 5,  // our server is about to be asked
    Made = 6,    // it said yes: a save has to hold that
    Done = 7,    // over
};

struct Record {
    Step step{};
    uint64_t id = 0, at = 0;
    Bytes item;  // empty, or kItemSize bytes
};
struct Entry {
    Step step{};
    uint64_t at = 0;
    Bytes item;  // the last one a record of this id held
};
using Entries = std::map<uint64_t, Entry>;

inline constexpr size_t kHead = 22;  // checksum, step, has item, id, time
inline constexpr size_t kRecordMax = kHead + item_offer::kItemSize;
inline constexpr uint64_t kMaxFile = 16u << 20;  // far beyond any real journal

inline uint32_t checksum(Span b) {  // FNV-1a
    uint32_t h = 2166136261u;
    for (const uint8_t c : b) h = (h ^ c) * 16777619u;
    return h;
}

inline Bytes encode(const Record& r) {
    Bytes b(kHead);
    const bool has = r.item.size() == item_offer::kItemSize;
    b[4] = static_cast<uint8_t>(r.step), b[5] = has;
    item_offer::put(b, 6, r.id), item_offer::put(b, 14, r.at);
    if (has) b.insert(b.end(), r.item.begin(), r.item.end());
    item_offer::put(b, 0, checksum(Span(b).subspan(4)));
    return b;
}

inline void note(Entries& entries, const Record& r) {
    Entry& e = entries[r.id];
    if (e.step == Step::Done) return;  // an id is never opened again: the other player may repeat itself
    e.step = r.step, e.at = r.at;
    if (!r.item.empty()) e.item = r.item;
    if (r.step == Step::Done) e.item.clear();
}

// Every whole record from the start of `file`; `good` = the bytes they take.
inline Entries replay(Span file, size_t& good) {
    Entries entries;
    for (good = 0; file.size() - good >= kHead;) {
        const Span b = file.subspan(good);
        const size_t n = b[5] ? kRecordMax : kHead;
        if (b[5] > 1 || n > b.size() || b[4] < 1 || b[4] > 7 ||
            item_offer::get<uint32_t>(b, 0) != checksum(b.subspan(4, n - 4))) {
            break;
        }
        Record r{static_cast<Step>(b[4]), item_offer::get<uint64_t>(b, 6), item_offer::get<uint64_t>(b, 14), {}};
        r.item.assign(b.begin() + kHead, b.begin() + n);
        note(entries, r);
        good += n;
    }
    return entries;
}

// shortcut: a guess at how long the game takes to get a change into a save it
// writes; the play test's log ([coop] gift_log) decides it.
inline constexpr uint64_t kSaveMargin = 10ull * 10'000'000;  // 10 s

// The newest save certainly holds what happened at `at`.
inline bool saved_since(uint64_t newest_save, uint64_t at) { return newest_save > at + kSaveMargin; }

// Once at start, before the game can write a save in this run: what the last run
// left open, as records to append (and note). `newest_save` = 0: the save
// folder could not be read, so nothing is decided, and the caller gives and
// takes no gear in this run.
inline std::vector<Record> recover(const Entries& entries, uint64_t newest_save, uint64_t now) {
    std::vector<Record> out;
    if (!newest_save) return out;
    for (const auto& [id, e] : entries) {
        const auto then = [&, id = id](Step s) { out.push_back({s, id, now, {}}); };
        switch (e.step) {
            case Step::Removing: then(Step::Done); break;  // the save has it, or that cannot be told
            case Step::Removed:
                if (!saved_since(newest_save, e.at)) then(Step::Done);  // the loaded save still has it, or may
                break;
            case Step::Making:
            case Step::Made:
                // Not in any save: make it again. Else it is in one, or may be: never again.
                then(newest_save <= e.at ? Step::Held : Step::Done);
                break;
            default: break;
        }
    }
    return out;
}

// Appends the record and has it on disk. false: do not take the step.
inline bool append(const std::filesystem::path& file, const Record& r) {
    const Bytes b = encode(r);
    const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER zero{}, end{};
    DWORD n = 0;
    bool ok = SetFilePointerEx(h, zero, &end, FILE_END) != 0;
    if (ok) {
        ok = WriteFile(h, b.data(), static_cast<DWORD>(b.size()), &n, nullptr) && n == b.size() && FlushFileBuffers(h);
        // No half a record, for the next one to be hidden behind.
        if (!ok && SetFilePointerEx(h, end, nullptr, FILE_BEGIN)) SetEndOfFile(h);
    }
    CloseHandle(h);
    return ok;
}

// The journal as it stands; a record cut short by a crash is cut off the file.
// nullopt: it is there and cannot be trusted or read; it is left as it is, and
// the caller gives and takes no gear.
inline std::optional<Entries> load(const std::filesystem::path& file) {
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) return ec ? std::nullopt : std::optional<Entries>(Entries{});
    const auto size = std::filesystem::file_size(file, ec);
    if (ec || size > kMaxFile) return std::nullopt;
    Bytes data(static_cast<size_t>(size));
    {
        std::ifstream in(file, std::ios::binary);
        if (!in || !in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size))) return std::nullopt;
    }
    size_t good = 0;
    Entries entries = replay(data, good);
    // Only a write cut short may be cut off, and that is shorter than the record it began (only Removing and
    // Held are written with an item). Anything else is damage: what stands behind it must not be thrown away.
    // shortcut: a crash that leaves a record at full length with wrong bytes reads as damage too, and gear
    // gifts then stay off until the file is removed.
    const size_t left = data.size() - good;
    const bool item = left > 5 && data[good + 5] == 1 &&
                      (data[good + 4] == static_cast<uint8_t>(Step::Removing) ||
                       data[good + 4] == static_cast<uint8_t>(Step::Held));
    if (left >= (item ? kRecordMax : kHead)) return std::nullopt;
    if (good < data.size()) {
        std::filesystem::resize_file(file, good, ec);
        if (ec) return std::nullopt;
    }
    return entries;
}

}  // namespace cdmp::gift_journal
