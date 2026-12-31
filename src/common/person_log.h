#pragma once
// What the host's game says about a copied actor that the relay does not forward: a bag put down or picked up, a tool,
// something docked, a scene object. Which message does it is not known yet, so the host logs them, capped
// (enemy_relay.cpp); a session's log then says what to forward. Pure logic, unit-tested.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <utility>

#include "common/hit_batch.h"

namespace cdmp::person_log {

// The messages a carried or worn thing can go by (build 4090): more lines of each of these than of the others.
inline constexpr uint16_t kOpActorLoadDataAck = 2005;  // a thing loading (a bag on the ground, a tool)
inline constexpr uint16_t kOpRemoveActorAck = 2514;    // ... and going
inline constexpr uint16_t kOpUnequipItemOnlyAck = 2580, kOpEquipItemOnlyAck = 2778;
inline constexpr uint16_t kOpOtherEquipItemAck = 2852, kOpOtherUnequipItemAck = 3172;
inline constexpr uint16_t kOpUnequipItemListByItemDestroyAck = 2344, kOpAddVisualEquipItemAck = 2643;
inline constexpr uint16_t kOpChangeDockingSocketByFrameEventAck = 2135, kOpAttachDockingChildActorAck = 2224;
inline constexpr uint16_t kOpDetachFromDockingParentActorAck = 2280, kOpDetachGimmickAllFromAttachParentAck = 2115;
inline constexpr uint16_t kOpCreateNPCScheduleSceneObjectAck = 3177, kOpDestroyNPCScheduleSceneObjectAck = 2652;
inline constexpr uint16_t kOpChangeNPCScheduleMiseensceneAck = 2631, kOpRequestDelayedEquipmentInOutAck = 3130;
inline constexpr uint16_t kOpDoFrameEventReq = 2606, kOpDockingPreemptionReq = 2429, kOpSpawnDockingActorReq = 2443;
inline constexpr uint16_t kOpAttachDockingChildActorReq = 3024, kOpDetachFromDockingParentActorReq = 2487;
// Not a message: the line about a thing docked on an actor when its copy is sent. Counted apart, or the sends alone use
// up the lines for a thing loading (95 of the 227 sends in the host's 0.6.3 log lost one).
inline constexpr uint16_t kOpDockedAtSend = 0xFFFF;
inline constexpr uint16_t kThingOps[] = {
    kOpActorLoadDataAck,            kOpRemoveActorAck,
    kOpUnequipItemOnlyAck,          kOpEquipItemOnlyAck,
    kOpOtherEquipItemAck,           kOpOtherUnequipItemAck,
    kOpUnequipItemListByItemDestroyAck, kOpAddVisualEquipItemAck,
    kOpChangeDockingSocketByFrameEventAck, kOpAttachDockingChildActorAck,
    kOpDetachFromDockingParentActorAck,    kOpDetachGimmickAllFromAttachParentAck,
    kOpCreateNPCScheduleSceneObjectAck,    kOpDestroyNPCScheduleSceneObjectAck,
    kOpChangeNPCScheduleMiseensceneAck,    kOpRequestDelayedEquipmentInOutAck,
    kOpDoFrameEventReq,             kOpDockingPreemptionReq,
    kOpSpawnDockingActorReq,        kOpAttachDockingChildActorReq,
    kOpDetachFromDockingParentActorReq,    kOpDockedAtSend};

// shortcut: a key deeper than this in a message is not found; look further if a session's log shows nothing.
inline constexpr size_t kScanBytes = 64;
// Lines a session: of what is told apart (kPerEventOp), of a thing's message, of any other; kTotal for persons and
// as many for enemies.
inline constexpr uint32_t kPerEventOp = 100, kPerThingOp = 20, kPerOtherOp = 4, kTotal = 600;

// What a message says, to log one line of each: an FNV-1a of those bytes (never 0).
inline uint64_t what_of(std::span<const uint8_t> bytes) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (const uint8_t b : bytes) h = (h ^ b) * 0x100000001B3ull;
    return h | 1;
}

// The frame event of a DoFrameEventReq (its accessor and tag: not who, where or when); 0 if not laid out as we know it.
inline uint64_t frame_event_of(std::span<const uint8_t> p) {
    const auto f = hit_batch::frame_head(p.data(), p.size());
    return f ? what_of(p.subspan(hit_batch::kFrameAccessor, hit_batch::accessor_size(f->type) + 2)) : 0;
}

struct Hit {
    uint32_t key;
    size_t at;
};

// The first key of `keys` (a set, or a map by actor key) in the first `scan` bytes of `msg`.
template <class Keys>
std::optional<Hit> find_key(std::span<const uint8_t> msg, const Keys& keys, size_t scan = kScanBytes) {
    if (keys.empty()) return std::nullopt;
    for (size_t at = 0; at + 4 <= std::min(msg.size(), scan); ++at) {
        uint32_t k;
        std::memcpy(&k, msg.data() + at, 4);
        if (keys.count(k)) return Hit{k, at};
    }
    return std::nullopt;
}

class Caps {
public:
    // True if a line about this opcode may still be written. Persons and enemies, and each direction, are counted
    // apart, or a fight would use up the lines a townsperson's bag needs. `what` (not 0) is what the message says: one
    // line for each, so that whoever repeats theirs takes no more of them.
    bool take(uint16_t op, bool from_client, bool person, uint64_t what = 0) {
        if (total_[person] >= kTotal) return false;
        const bool thing = std::find(std::begin(kThingOps), std::end(kThingOps), op) != std::end(kThingOps);
        const uint32_t kind = op | (from_client ? 0x10000u : 0u) | (person ? 0x20000u : 0u);
        uint32_t& n = used_[kind];
        if (n >= (what ? kPerEventOp : thing ? kPerThingOp : kPerOtherOp)) return false;
        if (what && !seen_.emplace(kind, what).second) return false;
        ++n, ++total_[person];
        return true;
    }
    bool full() const { return total_[0] >= kTotal && total_[1] >= kTotal; }

private:
    std::map<uint32_t, uint32_t> used_;
    std::set<std::pair<uint32_t, uint64_t>> seen_;
    uint32_t total_[2] = {};
};

// Trace bags: a schedule action of a person that their copy gets as wait_default may be the bag put down or picked
// up. One line for each (person, before, after), so standing up from an action is told apart from starting it;
// `cap` lines in all, the last quarter kept for carriers (something docked).
// shortcut: silent past the cap and on a repeat; a missing line or time stamp then proves nothing.
class Replaced {
public:
    explicit Replaced(uint32_t cap) : cap_(cap) {}
    bool take(uint32_t key, uint32_t prev, uint32_t next, bool carrier) {
        if (n_ >= (carrier ? cap_ : cap_ - cap_ / 4) || !seen_.insert({key, prev, next}).second) return false;
        ++n_;
        return true;
    }

private:
    uint32_t cap_, n_ = 0;
    std::set<std::array<uint32_t, 3>> seen_;
};

}  // namespace cdmp::person_log
