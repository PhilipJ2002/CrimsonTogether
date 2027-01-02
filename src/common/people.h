#pragma once
// The townsfolk near the two players are the host's: villagers and guards who are no enemy of anybody's. The host copies
// them and lists those it cannot (RelKind::People); the guest hides its own one behind a copy that stands there, and
// talks to its own through that copy (rename_talk). Enemies are no part of this: they go by enemy_twin.h and the
// enemy zone. Pure logic, unit-tested.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/enemy_load.h"
#include "common/enemy_twin.h"

namespace cdmp::people {

inline constexpr float kNearM = 70.0f;  // copied when this near either player
inline constexpr float kDropM = 90.0f;  // and dropped beyond this from both
inline constexpr size_t kMax = 32;      // copies of townsfolk at once, on top of the enemies'

// No faction, or one the tables know as harmless. One newer than the tables may be learnt as hostile.
inline bool is_civilian(uint32_t faction) {
    return !enemy_load::is_table_hostile_faction(faction) && !enemy_load::may_learn_faction(faction);
}

// nullopt: not a townsperson. A townsman's day is a schedule that is in no table, so unlike an enemy's
// (enemy_load::from_quest_stage) only a scene's counts as a quest's stage.
inline std::optional<enemy_twin::Spawn> spawn_of(std::span<const uint8_t> load) {
    const auto h = enemy_load::read_head(load);
    if (!h || h->type != 3 || h->owner != 0 || !is_civilian(h->faction) || enemy_load::is_excluded_variant(h->variant)) {
        return std::nullopt;
    }
    const auto at = enemy_load::last_transform(load);
    const auto tail = enemy_load::parse_tail(load);
    if (!at || !tail || !tail->hierarchy.empty()) return std::nullopt;
    const auto o = enemy_load::origin(load);
    const bool scene = o.kind == enemy_load::OriginKind::Sequence && enemy_load::origin_class(o.id) != 1;
    return enemy_twin::Spawn{enemy_load::spawn_identity(load), h->variant, h->faction, at->pos, scene};
}

// Neither a leader nor a member of a group.
// shortcut: one of a group gets no copy of its own accord and is never hidden without one, until hiding one of a group
// is tried.
inline bool alone(std::span<const uint8_t> load) {
    const auto tail = enemy_load::parse_tail(load);
    return tail && !tail->parent && tail->children.empty();
}

// For the logs: why somebody who is no enemy gets no copy of its own accord. nullptr: it may get one, or it is an
// enemy.
inline const char* why_not(std::span<const uint8_t> load) {
    const auto h = enemy_load::read_head(load);
    if (!h || h->type != 3 || enemy_load::is_table_hostile_faction(h->faction)) return nullptr;
    if (h->owner != 0) return "it has an owner";
    if (!is_civilian(h->faction)) return "its faction is newer than the mod's tables";
    if (enemy_load::is_excluded_variant(h->variant)) return "a boss or unique";
    if (!spawn_of(load)) return "no readable place or ties, or it carries something of its own (hierarchy)";
    return alone(load) ? nullptr : "one of a group";
}

// The same one by its schedule or sequence and its looks, wherever it walked (123 of 514 people stood over 10 m apart
// in the two worlds, 31 Dec). Says who it is only while each world has just one like it.
inline bool kin(const enemy_twin::Spawn& a, const enemy_twin::Spawn& b) {
    const auto k = enemy_load::identity_kind(a.identity);
    return (k == enemy_load::OriginKind::Schedule || k == enemy_load::OriginKind::Sequence) &&
           a.identity == b.identity && a.variant == b.variant && a.faction == b.faction;
}

// enemy_twin::same, but only with the same looks. A townsman has one variant in both worlds (511 of 514 by schedule, 53
// of 53 by scene), and a point with no spawn id draws another person in each, a fisherman here and a porter there
// (ids-enemigos-verificacion.md 4): the enemies' "same faction within 3 m" would have us talk to another villager.
// A faction node's post draws its variant anew in each world (4.3): there node and slot say who it is.
inline std::optional<float> alike(const enemy_twin::Spawn& a, const enemy_twin::Spawn& b) {
    const bool post = enemy_load::identity_kind(a.identity) == enemy_load::OriginKind::FactionNode;
    return post || a.variant == b.variant ? enemy_twin::same(a, b) : std::nullopt;
}

// ---- RelKind::People, host -> guest, whole each time it changes:
//   u8 1 = complete | u16 n | n x (u64 spawn identity | u32 variant | u32 faction | 3 x f32 place)
struct List {
    bool complete = false;  // every townsperson that gets a copy has one, and our world has had time to load
    std::vector<enemy_twin::Spawn> apart;  // civilians near the host with no copy: the guest keeps its own of these
};
inline constexpr size_t kListHead = 3, kListEntry = 28, kMaxApart = 128;
inline std::vector<uint8_t> encode(const List& l) {
    const size_t n = std::min(l.apart.size(), kMaxApart);
    std::vector<uint8_t> b(kListHead + n * kListEntry);
    const auto put = [&](size_t at, const auto& v) { std::memcpy(b.data() + at, &v, sizeof v); };
    b[0] = l.complete && n == l.apart.size() ? 1 : 0;  // a cut list says nothing about who is missing
    put(1, static_cast<uint16_t>(n));
    for (size_t i = 0; i < n; ++i) {
        const auto& s = l.apart[i];
        const size_t at = kListHead + i * kListEntry;
        put(at, s.identity), put(at + 8, s.variant), put(at + 12, s.faction);
        put(at + 16, s.place.x), put(at + 20, s.place.y), put(at + 24, s.place.z);
    }
    return b;
}
inline std::optional<List> decode(std::span<const uint8_t> b) {
    if (b.size() < kListHead || b[0] > 1) return std::nullopt;
    const auto get = [&](size_t at, auto& v) { std::memcpy(&v, b.data() + at, sizeof v); };
    uint16_t n = 0;
    get(1, n);
    if (n > kMaxApart || b.size() != kListHead + n * kListEntry) return std::nullopt;
    List l;
    l.complete = b[0] == 1;
    for (size_t i = 0; i < n; ++i) {
        enemy_twin::Spawn s;
        const size_t at = kListHead + i * kListEntry;
        get(at, s.identity), get(at + 8, s.variant), get(at + 12, s.faction);
        get(at + 16, s.place.x), get(at + 20, s.place.y), get(at + 24, s.place.z);
        if (!enemy_twin::decode(enemy_twin::encode({0, s.identity})) || !std::isfinite(s.place.x) ||
            !std::isfinite(s.place.y) || !std::isfinite(s.place.z)) {
            return std::nullopt;
        }
        l.apart.push_back(s);
    }
    return l;
}

// When one of ours that the host does not have goes: not at once, for the host's game may not have loaded that spot
// yet (31 Dec: 19 s in a camp). A copy standing right beside says it has.
// shortcut: one only in our world that we ride past is within kNearM for some 12 s, so it stays. Hiding it sooner
// needs a way to tell it from a quest's person with no readable origin (the "went by" lines).
inline constexpr uint64_t kAloneMs = 45000, kAloneBesideMs = 5000;
inline constexpr float kBesideM = 20.0f;
inline bool left_over_goes(uint64_t alone_ms, float nearest_copy_m) {
    return alone_ms >= kAloneMs || (alone_ms >= kAloneBesideMs && nearest_copy_m <= kBesideM);
}

// ---- talking to a copy. The guest's own server has never heard of a copy, so the messages of a conversation are
// renamed on their way: the copy's key to our own hidden one's going out, and back coming in. Payload offsets of
// 1.0.0.4090, from a talk captured on 2 Jan; 3119 (refused) as loot_twin reads it.
struct TalkKey {
    uint16_t op;
    uint8_t size;  // that message's payload is at least this long
    int8_t actor;  // where who does it stands, which must be our player (NPCs do these with each other too); -1: any
    uint8_t at;    // where the key stands
};
inline constexpr uint16_t kOpSetQuestDialogObstacleReq = 2446;  // u32 whom | u8 on
inline constexpr TalkKey kTalkRequests[] = {
    {2535, 4, -1, 0},  // SetQuestDialogReq: what someone has to say, which the client asks by itself
    {2877, 25, 0, 4},  // InteractionPreemptionStepReq
    {3134, 16, 0, 4},  // InteractionDoStepReq
    {kOpSetQuestDialogObstacleReq, 5, -1, 0},
};
inline constexpr TalkKey kTalkAnswers[] = {
    {2959, 9, -1, 5},    // SetQuestDialogAck
    {3063, 29, 4, 8},    // InteractionPreemptionStepSuccessAck
    {3119, 23, 0, 4},    // InteractionPreemptionStepFailAck
    {2494, 20, 4, 8},    // InteractionDoStepSuccessAck
    {2767, 9, -1, 4},    // SetQuestDialogObstacleAck
    {2324, 12, -1, 0},   // SetFieldNPCSaveDataKeyAck: it names the one twice
    {2324, 12, -1, 4},
    {2291, 15, -1, 11},  // FriendlyDataListAck: its first entry
};
inline bool is_talk(std::span<const TalkKey> table, uint16_t op) {
    return std::any_of(table.begin(), table.end(), [&](const TalkKey& t) { return t.op == op; });
}
// Puts what `other(key)` returns in the place of each key that `table` finds in this message; 0: left as it is. `own`:
// our player's key. True: something was put.
template <class Other>
bool rename_talk(std::span<const TalkKey> table, uint16_t op, std::span<uint8_t> payload, uint32_t own, Other&& other) {
    bool renamed = false;
    for (const TalkKey& t : table) {
        if (t.op != op || payload.size() < t.size) continue;
        uint32_t actor = 0, key = 0;
        if (t.actor >= 0) {
            std::memcpy(&actor, payload.data() + t.actor, 4);
            if (!own || actor != own) continue;
        }
        std::memcpy(&key, payload.data() + t.at, 4);
        if (const uint32_t to = other(key)) std::memcpy(payload.data() + t.at, &to, 4), renamed = true;
    }
    return renamed;
}

// The obstacle a conversation sets on our own through a copy is lifted on that same one, also when the two are no pair
// any more: the players parted, or the copy died or went, with the conversation open.
struct Obstacle {
    uint32_t copy = 0, ours = 0;
    // `paired`: our own behind `who` now, 0: none. Returns whom the message is to name, 0: as it is.
    uint32_t target(uint32_t who, bool on, uint32_t paired) {
        if (!on && who == copy) return ours;
        if (on && paired) copy = who, ours = paired;
        return paired;
    }
};

// The copy we talk to stays where it is and looks at us: the host's game knows nothing of our talk and goes on with
// its own. A conversation holds it from when it sets its obstacle until it lifts it; a press with none (a greeting),
// for kHoldPressMs.
// shortcut: trade or a gift that sets no obstacle also holds only that long; hold by their messages once traced.
inline constexpr uint64_t kHoldPressMs = 8000, kHoldTalkMs = 180000;  // the second: a lifting that never comes
inline constexpr float kHoldReachM = 10.0f;                           // beyond this we have walked off
class TalkHold {
public:
    void press(uint32_t who, uint64_t now) {
        until_ = std::max(who == copy_ ? until_ : uint64_t{0}, now + kHoldPressMs);
        copy_ = who;
    }
    void talk(uint32_t who, uint64_t now) { copy_ = who, until_ = now + kHoldTalkMs; }
    void end(uint32_t who) {
        if (who == copy_) copy_ = 0;
    }
    bool holds(uint32_t who, uint64_t now) const { return who && who == copy_ && now < until_; }

private:
    uint32_t copy_ = 0;
    uint64_t until_ = 0;
};

// The rotation of one at `from` who looks at `to`, about the up axis. The game's forward is -Z.
inline proto::Quat facing(const proto::Vec3& from, const proto::Vec3& to) {
    const float half = std::atan2(from.x - to.x, from.z - to.z) / 2;
    return {0.0f, std::sin(half), 0.0f, std::cos(half)};
}

// ---- for the logs of both PCs: each civilian by everything that the loads of the two worlds could be matched on, so a
// session shows why people do not match. One line an actor, kCivilianLines of them a session.
inline constexpr size_t kCivilianLines = 600;
class CivilianLog {
public:
    // nullopt: no civilian, told before, or enough for this session.
    std::optional<std::string> line(uint32_t key, std::span<const uint8_t> load) {
        const auto h = enemy_load::read_head(load);
        if (!h || h->type != 3 || h->owner != 0 || !is_civilian(h->faction)) return std::nullopt;
        if (told_.size() >= kCivilianLines || !told_.insert(key).second) return std::nullopt;
        const auto o = enemy_load::origin(load);
        const auto at = enemy_load::last_transform(load);
        const auto tail = enemy_load::parse_tail(load);
        return std::format(
            "People: civilian 0x{:08X} \"{}\" variant {} faction {} origin {} 0x{:08X}/{} at {} {}", key,
            enemy_load::name(load), h->variant, h->faction, static_cast<char>(o.kind), o.id, o.sub,
            at ? std::format("({:.1f}, {:.1f}, {:.1f})", at->pos.x, at->pos.y, at->pos.z) : std::string("?"),
            !tail                  ? "ties unreadable"
            : tail->parent         ? "in a group (member)"
            : tail->children.empty() ? "alone"
                                     : "in a group (leader)");
    }

private:
    std::set<uint32_t> told_;
};

// The townsfolk copies and which of ours each stands in for. A book of its own: no townsperson counts as a camp that
// has come, or leaves a grave that hides enemies.
class Book : public enemy_twin::TwinBook {
public:
    // While we are together, who died as a copy stays gone: ours is never killed for it.
    void together(bool on) { together_ = on; }
    void told(uint32_t copy, uint64_t identity) {
        if (copies_.size() >= kMaxCopies && !copies_.count(copy)) {  // the first to die makes room
            auto first = copies_.end();
            for (auto c = copies_.begin(); c != copies_.end(); ++c) {
                if (c->second.died_ms && (first == copies_.end() || c->second.died_ms < first->second.died_ms)) first = c;
            }
            if (first != copies_.end()) copies_.erase(first);
        }
        TwinBook::told(copy, identity);
    }
    // The host sent it; it may wait for its turn, or for good once it failed.
    void coming(uint32_t copy, const enemy_twin::Spawn& spawn) {
        if (copies_.count(copy)) coming_[copy] = spawn;
    }
    // Ours may turn out to be a copy that has not stood yet: nobody to call left over.
    bool expects(const enemy_twin::Spawn& ours) const {
        return std::any_of(coming_.begin(), coming_.end(), [&](const auto& e) {
            const auto c = copies_.find(e.first);
            if (c == copies_.end() || c->second.spawn || c->second.died_ms) return false;
            const auto theirs = with_identity(e.second, c->second);
            return alike(theirs, ours) || kin(theirs, ours);
        });
    }
    void forget(uint32_t copy) { copies_.erase(copy), coming_.erase(copy); }  // the key is another's now
    void gone(uint32_t copy, bool for_good) {
        TwinBook::gone(copy, for_good);
        if (for_good) coming_.erase(copy);
    }
    void clear() { TwinBook::clear(), coming_.clear(), stages_.clear(); }
    // `ours`: every one of ours that may be paired, not only a newcomer: one alone passes for the only one like it.
    void match(const std::vector<std::pair<uint32_t, enemy_twin::Spawn>>& ours) {
        std::vector<std::pair<uint32_t, enemy_twin::Spawn>> here;
        for (const auto& [copy, c] : copies_) {
            if (c.stands() && !c.ours) here.emplace_back(copy, with_identity(*c.spawn, c));
        }
        pair(here, ours, &Copy::ours, alike);
        for (auto& [copy, c] : copies_) {
            if (!c.stands() || c.ours) continue;
            const auto theirs = with_identity(*c.spawn, c);
            const auto like = [&](const auto& o) {
                return o.second.stands() && kin(theirs, with_identity(*o.second.spawn, o.second));
            };
            if (std::count_if(copies_.begin(), copies_.end(), like) != 1 || expects(theirs)) continue;  // or one to come
            const auto by_kin = [&](const auto& one) { return kin(theirs, one.second); };
            const auto only = std::find_if(ours.begin(), ours.end(), by_kin);
            if (only != ours.end() && std::count_if(ours.begin(), ours.end(), by_kin) == 1 && !copy_of(only->first)) {
                c.ours = only->first;
            }
        }
        for (const auto& [key, spawn] : ours) {
            if (spawn.stage && copy_of(key)) stages_.insert(key);
        }
    }
    uint32_t stands_for(uint32_t key) const { return copy_of(key); }  // the copy, 0: none
    std::vector<uint32_t> standing() const {
        std::vector<uint32_t> out;
        for (const auto& [copy, c] : copies_) {
            if (c.stands()) out.push_back(copy);
        }
        return out;
    }
    bool hides(uint32_t key, uint64_t now) const {
        const auto c = copies_.find(copy_of(key));
        return c != copies_.end() &&
               (!c->second.died_ms || stays_dead(c->second) || now - c->second.died_ms < kAliveAfterMs);
    }
    void expire(uint64_t now) {
        std::erase_if(copies_, [&](const auto& c) {
            return c.second.died_ms && now - c.second.died_ms >= kAliveAfterMs && !stays_dead(c.second);
        });
    }
    bool dead(uint32_t copy) const {
        const auto c = copies_.find(copy);
        return c != copies_.end() && c->second.died_ms;
    }

private:
    // A scene's own comes back, so it can still be finished by hand (one that a quest placed by a schedule does not: it
    // reads like any townsman's day).
    bool stays_dead(const Copy& c) const { return together_ && c.ours && !stages_.count(c.ours); }
    std::map<uint32_t, enemy_twin::Spawn> coming_;
    std::set<uint32_t> stages_;
    bool together_ = false;
};

}  // namespace cdmp::people
