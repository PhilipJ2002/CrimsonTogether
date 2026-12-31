#include "mod/input/pad.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <xinput.h>

#include <algorithm>
#include <atomic>
#include <iterator>
#include <string>

#include "mod/log.h"

namespace cdmp::input {
namespace {

constexpr ULONGLONG kReadMs = 10;
constexpr ULONGLONG kXboxLookMs = 1000;  // one empty slot this often (the game asks an empty slot once a second too)
constexpr ULONGLONG kSonyLookMs = 3000;

std::atomic<pad::Device> g_device{pad::Device::Keyboard};
bool g_mark = false;  // the reading thread's

using GetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

// The game links xinput1_4.dll, and that copy is where Steam Input puts its pads.
GetStateFn xinput_get_state() {
    HMODULE dll = GetModuleHandleW(L"xinput1_4.dll");
    if (!dll) dll = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return dll ? reinterpret_cast<GetStateFn>(GetProcAddress(dll, "XInputGetState")) : nullptr;
}

pad::Reading read_xbox(ULONGLONG now) {
    static const GetStateFn get_state = xinput_get_state();
    static bool there[XUSER_MAX_COUNT]{};
    static DWORD next = 0;
    static ULONGLONG looked = 0;
    pad::Reading out;
    if (!get_state) return out;
    // Asking for a pad that is not there makes Windows search its devices (measured 0.4 ms, at worst 2).
    DWORD look = XUSER_MAX_COUNT;
    if (now - looked >= kXboxLookMs) {
        looked = now;
        look = next;
        next = (next + 1) % XUSER_MAX_COUNT;
    }
    for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i) {
        if (!there[i] && i != look) continue;
        XINPUT_STATE state{};
        const bool found = get_state(i, &state) == ERROR_SUCCESS;
        if (found && !there[i]) log::info("Input: Xbox pad (or one that looks like it) in slot {}", i);
        there[i] = found;
        if (!found) continue;
        const XINPUT_GAMEPAD& g = state.Gamepad;
        const auto away = [](SHORT v) { return v > 10000 || v < -10000; };
        out.revive |= (g.wButtons & XINPUT_GAMEPAD_A) != 0;
        out.mark |= (g.wButtons & XINPUT_GAMEPAD_BACK) != 0;  // View
        out.used |= g.wButtons || g.bLeftTrigger > 60 || g.bRightTrigger > 60 || away(g.sThumbLX) || away(g.sThumbLY) ||
                    away(g.sThumbRX) || away(g.sThumbRY);
    }
    return out;
}

// A PlayStation pad without Steam Input is no XInput pad. The game reads it itself and opens it shared for
// reading and writing (CreateFileW at 0x144D423C5 and 0x144D44F8B); Windows gives every reader its own copy
// of the reports, so ours takes nothing from the game's. We never write to the pad.
struct SonyPad {
    HANDLE file = INVALID_HANDLE_VALUE;
    pad::Sony kind = pad::Sony::None;
    OVERLAPPED io{};
    bool reading = false;  // Windows still writes to `io` and `report`: this struct must stay where it is
    uint8_t report[1024];
    DWORD report_size = 0;
    pad::Reading last;
};

// shortcut: only the first PlayStation pad that opens, read them all when somebody has two connected
void open_sony(SonyPad& p) {
    GUID hid;
    HidD_GetHidGuid(&hid);
    ULONG size = 0;
    if (CM_Get_Device_Interface_List_SizeW(&size, &hid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS) return;
    std::wstring list(size, L'\0');
    if (!size || CM_Get_Device_Interface_ListW(&hid, nullptr, list.data(), size, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS) {
        return;
    }
    for (const wchar_t* path = list.c_str(); *path; path += wcslen(path) + 1) {
        std::wstring lower = path;
        CharLowerW(lower.data());
        p.kind = pad::sony_pad(lower);
        if (p.kind == pad::Sony::None) continue;
        const HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_OVERLAPPED, nullptr);
        if (file == INVALID_HANDLE_VALUE) continue;  // another program keeps it to itself
        PHIDP_PREPARSED_DATA data = nullptr;
        HIDP_CAPS caps{};
        const bool known = HidD_GetPreparsedData(file, &data) && HidP_GetCaps(data, &caps) == HIDP_STATUS_SUCCESS;
        if (data) HidD_FreePreparsedData(data);
        if (!known || !caps.InputReportByteLength || caps.InputReportByteLength > sizeof p.report) {
            CloseHandle(file);
            continue;
        }
        HidD_SetNumInputBuffers(file, 2);  // the newest are enough
        p.file = file;
        p.report_size = caps.InputReportByteLength;
        log::info("Input: PlayStation pad ({})", p.kind == pad::Sony::DualSense ? "DualSense" : "DualShock 4");
        return;
    }
}

pad::Reading read_sony(ULONGLONG now) {
    static SonyPad p;
    static ULONGLONG looked = 0;
    if (p.file == INVALID_HANDLE_VALUE) {
        if (now - looked < kSonyLookMs) return {};
        looked = now;
        open_sony(p);
        if (p.file == INVALID_HANDLE_VALUE) return {};
    }
    const auto gone = [] {
        CloseHandle(p.file);
        p.file = INVALID_HANDLE_VALUE;
        p.last = {};
        return pad::Reading{};
    };
    // Take what has arrived, up to the read that has to wait: never waits itself.
    for (int i = 0; i < 8; ++i) {
        if (!p.reading) {
            p.io = {};
            if (!ReadFile(p.file, p.report, p.report_size, nullptr, &p.io) && GetLastError() != ERROR_IO_PENDING) return gone();
            p.reading = true;
        }
        DWORD got = 0;
        if (!GetOverlappedResult(p.file, &p.io, &got, FALSE)) {
            if (GetLastError() == ERROR_IO_INCOMPLETE) break;
            p.reading = false;
            return gone();
        }
        p.reading = false;
        if (const auto r = pad::sony_report(p.kind, {p.report, got})) p.last = *r;
    }
    return p.last;
}

bool down(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }

// The keys of somebody who plays with keyboard and mouse. Not the mouse moving: a knock on the table is no input.
bool keys_used() {
    constexpr int kKeys[] = {'W', 'A', 'S', 'D', 'E', VK_SPACE, VK_SHIFT, VK_CONTROL, VK_LBUTTON, VK_RBUTTON};
    return std::any_of(std::begin(kKeys), std::end(kKeys), down);
}

}  // namespace

bool revive_held() {
    static ULONGLONG read = 0;
    static bool held = false;
    const ULONGLONG now = GetTickCount64();
    if (now - read < kReadMs) return held;
    read = now;
    const pad::Reading xbox = read_xbox(now), sony = read_sony(now);
    g_device = pad::last_used(g_device, keys_used(), xbox.used, sony.used);
    held = down('E') || xbox.revive || sony.revive;
    g_mark = xbox.mark || sony.mark;
    return held;
}

bool mark_held() {
    revive_held();  // reads the devices when the last reading is old
    return g_mark;
}

pad::Device last_device() { return g_device; }

}  // namespace cdmp::input
