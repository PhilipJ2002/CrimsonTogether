#include "mod/game/safe_memory.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>

namespace cdmp::game {
namespace {

constexpr uintptr_t kMinAddress = 0x10000;
constexpr uintptr_t kMaxAddress = 0x00007FFFFFFFFFFFull;

// VirtualQuery walks a block to its end: a microsecond for a small one, over a hundred for the game's big ones,
// and one enemy's position takes 17 reads. So what it called readable is believed for kKnownMs, per thread. A page
// the game gives back meanwhile faults inside guarded_copy, as one given back between check and copy always did.
constexpr uint64_t kKnownMs = 50;
struct Known {
    uintptr_t begin = 0, end = 0;
    uint64_t until = 0;
};
thread_local std::array<Known, 32> t_known;
thread_local size_t t_next = 0;

bool pages_readable(uintptr_t addr, size_t size) {
    const uint64_t now = GetTickCount64();
    uintptr_t cur = addr;
    const uintptr_t end = addr + size;
    while (cur < end) {
        const auto known = std::find_if(t_known.begin(), t_known.end(), [&](const Known& k) {
            return k.begin <= cur && cur < k.end && now < k.until;
        });
        if (known != t_known.end()) {
            cur = known->end;
            continue;
        }
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof mbi) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
        const uintptr_t begin = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        cur = begin + mbi.RegionSize;
        // It answers from the asked page on: the same block asked about lower down replaces its entry.
        auto slot = std::find_if(t_known.begin(), t_known.end(), [&](const Known& k) { return k.end == cur; });
        if (slot == t_known.end()) slot = t_known.begin() + t_next++ % t_known.size();
        *slot = {begin, cur, now + kKnownMs};
    }
    return true;
}

// Kept free of C++ objects with destructors so __try is allowed here.
bool guarded_copy(void* out, const void* src, size_t size) {
    __try {
        std::memcpy(out, src, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

bool safe_read(uintptr_t addr, void* out, size_t size) {
    if (addr < kMinAddress || addr > kMaxAddress - size) return false;
    if (!pages_readable(addr, size)) return false;
    if (guarded_copy(out, reinterpret_cast<const void*>(addr), size)) return true;
    t_known = {};  // given back: ask again, so one freed block costs one fault and not one per read
    return false;
}

std::optional<uintptr_t> read_ptr(uintptr_t addr) {
    auto p = read<uintptr_t>(addr);
    if (!p || *p < kMinAddress || *p > kMaxAddress) return std::nullopt;
    return p;
}

bool has_vtable(uintptr_t obj, uintptr_t expected_vtable) {
    auto vt = read<uintptr_t>(obj);
    return vt && *vt == expected_vtable;
}

}  // namespace cdmp::game
