#pragma once
// RelKind::EnemyTwin on the guest: which of its own enemies is the one behind a copy of the host's. Ours is hidden
// while the copy stands in for it, or the guest would see the same enemy twice (native_suppress.h uses it).
// Pure logic, unit-tested.
//
// Both worlds spawn the same enemies at the same points, but a camp slot and a point with no id draw another
// individual in each world, a slot or a template holds several at once, and no key is the same
// (ids-enemigos-verificacion.md §4). So: the same spawn near the same place, the nearest first, one for each copy.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include "common/boss_state.h"
#include "common/enemy_load.h"

namespace cdmp::enemy_twin {

// The message: u32 copy key | u64 spawn identity (enemy_load.h) | u8 townsperson (people.h), exactly. Whoever takes
// it checks the key.
struct Message {
    uint32_t copy = 0;
    uint64_t identity = 0;
    bool townsperson = false;  // the host copies it as one of its townsfolk: the guest hides its own by those rules
};
inline std::vector<uint8_t> encode(const Message& m) {
    std::vector<uint8_t> b(13);
    std::memcpy(b.data(), &m.copy, 4);
    std::memcpy(b.data() + 4, &m.identity, 8);
    b[12] = m.townsperson;
    return b;
}
inline std::optional<Message> decode(std::span<const uint8_t> b) {
    if (b.size() != 13 || b[12] > 1) return std::nullopt;
    Message m;
    std::memcpy(&m.copy, b.data(), 4);
    std::memcpy(&m.identity, b.data() + 4, 8);
    m.townsperson = b[12] == 1;
    switch (enemy_load::identity_kind(m.identity)) {
        case enemy_load::OriginKind::Schedule:
        case enemy_load::OriginKind::Sequence:
        case enemy_load::OriginKind::FactionNode:
        case enemy_load::OriginKind::None:
        case enemy_load::OriginKind::Unknown: return m;
    }
    return std::nullopt;
}

// RelKind::CopyPose, guest -> host: u32 copy key | u8 1 = that copy holds its schedule's clips here, so its sit and
// work actions can go as they are.
struct Pose {
    uint32_t copy = 0;
    bool holds = false;
};
inline std::vector<uint8_t> encode_pose(const Pose& p) {
    std::vector<uint8_t> b(5);
    std::memcpy(b.data(), &p.copy, 4);
    b[4] = p.holds;
    return b;
}
inline std::optional<Pose> decode_pose(std::span<const uint8_t> b) {
    if (b.size() != 5 || b[4] > 1) return std::nullopt;
    Pose p;
    std::memcpy(&p.copy, b.data(), 4);
    p.holds = b[4] == 1;
    return p;
}

// What an enemy's load says to tell it from the others, in either world.
struct Spawn {
    uint64_t identity = 0;
    uint32_t variant = 0, faction = 0;
    proto::Vec3 place;   // where the load puts it
    bool stage = false;  // enemy_load::from_quest_stage
};
// nullopt: never one of a pair. The boss of a stage has its own rules (boss_share.h), any other is an enemy like
// the rest; a civilian (faction 0) is not hidden, we may be talking to it.
inline std::optional<Spawn> spawn_of(std::span<const uint8_t> load) {
    const auto h = enemy_load::read_head(load);
    const auto at = enemy_load::last_transform(load);
    if (!h || !at || h->type != 3 || !h->faction) return std::nullopt;
    if (enemy_load::is_excluded_variant(h->variant) && boss::stage_of(load)) return std::nullopt;
    return Spawn{enemy_load::spawn_identity(load), h->variant, h->faction, at->pos, enemy_load::from_quest_stage(load)};
}

// An enemy of our own game, as one that a copy may stand in for. A boss or unique that neither a faction node nor a
// schedule placed may be the boss of a quest stage, which we cannot tell on 4090 (boss::stage_of): hiding it would
// leave our quest without its boss. Ours stays, and the host's copy waits instead; if a sequence brought it in, what
// either of us takes off it comes off both (boss_share.cpp).
// A camp member is its camp's business (boss_share.cpp keeps none), so it is matched like the rest.
// Only for our own loads: a copy's comes without its origin.
// shortcut: a unique on a road stays too, and each of us fights their own; until a 4090 load says which is a quest's.
inline std::optional<Spawn> own_spawn(std::span<const uint8_t> load) {
    const auto h = enemy_load::read_head(load);
    const auto tail = enemy_load::parse_tail(load);
    if (h && enemy_load::is_excluded_variant(h->variant) && !(tail && tail->parent)) {
        const auto k = enemy_load::origin(load).kind;
        if (k != enemy_load::OriginKind::FactionNode && k != enemy_load::OriginKind::Schedule) return std::nullopt;
    }
    return spawn_of(load);
}

// The two may be the same enemy: how far apart their loads put them, in metres. nullopt: they are not.
inline std::optional<float> same(const Spawn& a, const Spawn& b) {
    constexpr float kOriginM = 40.0f;  // a camp's enemies load up to 20 m from their point in each world; the other
                                       // sites of a template are farther
    constexpr float kTypeM = 10.0f;    // no origin, the same type
    constexpr float kPointM = 3.0f;    // no origin, another type of the same faction at the same point
    const float dx = a.place.x - b.place.x, dy = a.place.y - b.place.y, dz = a.place.z - b.place.z;
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    const auto no_origin = [](const Spawn& s) {
        const auto k = enemy_load::identity_kind(s.identity);
        return k == enemy_load::OriginKind::None || k == enemy_load::OriginKind::Unknown;
    };
    // A camp one of us took has our guards at the slots of the other's bandits.
    if (a.faction != b.faction && !(enemy_load::is_table_hostile_faction(a.faction) &&
                                    enemy_load::is_table_hostile_faction(b.faction))) {
        return std::nullopt;
    }
    bool is = false;
    if (!no_origin(a) || !no_origin(b)) is = a.identity == b.identity && d <= kOriginM;
    else is = (a.variant == b.variant && d <= kTypeM) || (a.faction == b.faction && d <= kPointM);
    return is ? std::optional<float>(d) : std::nullopt;
}

// Hiding an enemy of a quest stage of ours would block our quest while quests are not shared: ours stays and the
// copy goes instead.
inline bool ours_stays(const Spawn& ours, bool shared) { return ours.stage && !shared; }

// Why a copy of the host's is not shown now, or no longer: it waits until this says nullptr. `shared`: both share
// quests and bosses; `own_boss`: our game has the same boss; `own_stays`: ours_stays() for the one of ours it is.
inline const char* copy_waits(bool boss, bool shared, bool own_boss, bool own_stays) {
    if (boss) return !shared ? "boss fights are not shared" : own_boss ? "your own game has this boss" : nullptr;
    return own_stays ? "your own quest has this enemy, and quests are not shared" : nullptr;
}

// The copies the host told us about and which enemy of ours each stands in for. A copy is told before it loads
// (it may wait for its turn), and its death may come before its own turn does.
class TwinBook {
public:
    // Once the copy died, ours stays hidden this long: the rewards code kills it meanwhile (loot_twin's tries are
    // over in 4 s). Still alive after that, it comes back, so our own quest can always be finished by hand.
    static constexpr uint64_t kAliveAfterMs = 5000;
    static constexpr size_t kMaxCopies = 256;  // loaded and waiting (also while we load)
    // A camp where a copy died stays "here" this long, or ours that load later stand there alive.
    static constexpr uint64_t kGraveMs = 10 * 60 * 1000;
    static constexpr size_t kMaxGraves = 64;

    void told(uint32_t copy, uint64_t identity) {
        if (Copy* c = entry(copy)) {
            // Another enemy under a key used before (a removed copy's is free again after 10 s).
            if (c->identity && c->identity != identity) *c = {};
            c->identity = identity;
        }
    }
    uint64_t identity_of(uint32_t copy) const {
        const auto c = copies_.find(copy);
        return c == copies_.end() ? 0 : c->second.identity;
    }
    // The copy is in our client, with this load.
    void loaded(uint32_t copy, const Spawn& spawn) {
        if (Copy* c = entry(copy); c && !c->died_ms) c->spawn = spawn, c->failed.reset(), c->back = 0;
    }
    // `loads_at`: what the load of one that never loaded says.
    void died(uint32_t copy, uint64_t now, const std::optional<Spawn>& loads_at = {}) {
        const auto c = copies_.find(copy);
        if (c == copies_.end() || c->second.died_ms) return;
        c->second.died_ms = now ? now : 1;
        const auto& at = c->second.spawn ? c->second.spawn : c->second.failed ? c->second.failed : loads_at;
        if (!at) return;
        if (graves_.size() >= kMaxGraves) graves_.erase(graves_.begin());
        graves_.emplace_back(at->place, now);
    }
    // Not in our client any more; `for_good`: the host removed it. One that died is forgotten by expire().
    void gone(uint32_t copy, bool for_good) {
        const auto c = copies_.find(copy);
        if (c == copies_.end() || c->second.died_ms) return;
        if (for_good) copies_.erase(c);
        else c->second.spawn.reset(), c->second.ours = 0;
    }
    // Forgets the copies that died that long ago; returns the enemies of ours that outlived them.
    std::vector<uint32_t> expire(uint64_t now) {
        std::vector<uint32_t> alive;
        std::erase_if(copies_, [&](const auto& c) {
            if (!c.second.died_ms || now - c.second.died_ms < kAliveAfterMs) return false;
            if (c.second.ours) alive.push_back(c.second.ours);
            return true;
        });
        return alive;
    }
    void clear() { copies_.clear(), graves_.clear(); }

    // The host's copies of the camp around this enemy of ours have come (one that has died counts, for kGraveMs).
    // Before, the zone hides nothing there: the host's game may not have loaded that camp yet, and the guest stood
    // in an empty one for 50 s (31 Dec).
    bool camp_here(const Spawn& ours, uint64_t now) const {
        constexpr float kCampM = 60.0f;
        const auto within = [&](const proto::Vec3& p) { return enemy_load::flat_distance(p, ours.place) <= kCampM; };
        return std::any_of(copies_.begin(), copies_.end(),
                           [&](const auto& c) { return c.second.spawn && within(c.second.spawn->place); }) ||
               std::any_of(graves_.begin(), graves_.end(),
                           [&](const auto& g) { return now - g.second < kGraveMs && within(g.first); });
    }
    // The copy will not be seen. `ours`: the one of ours that stays for it; 0: ours may load later (17 s, 31 Dec),
    // and stay() finds it.
    void failed(uint32_t copy, const Spawn& spawn, uint32_t ours = 0) {
        if (Copy* c = entry(copy)) c->failed = spawn, c->failed->identity = c->identity, c->back = ours;
    }
    bool any_failed() const {
        return std::any_of(copies_.begin(), copies_.end(), [](const auto& c) { return c.second.failed.has_value(); });
    }
    uint32_t back_of(uint32_t copy) const {  // 0: none
        const auto c = copies_.find(copy);
        return c == copies_.end() ? 0 : c->second.back;
    }
    // One enemy of ours for each failed copy that has none yet; returns all that stay, so it can be called each tick.
    std::vector<uint32_t> stay(const std::vector<std::pair<uint32_t, Spawn>>& ours) {
        std::vector<std::pair<uint32_t, Spawn>> theirs;
        for (const auto& [copy, c] : copies_) {
            if (c.failed && c.identity && !c.back && !c.died_ms) theirs.emplace_back(copy, with_identity(*c.failed, c));
        }
        pair(theirs, ours, &Copy::back);
        std::vector<uint32_t> out;
        for (const auto& [copy, c] : copies_) {
            if (c.back) out.push_back(c.back);
        }
        return out;
    }

    // Gives each living copy here the enemy of ours that it stands in for, if it has none yet.
    void match(const std::vector<std::pair<uint32_t, Spawn>>& ours) {
        std::vector<std::pair<uint32_t, Spawn>> theirs;
        for (const auto& [copy, c] : copies_) {
            if (c.stands() && !c.ours) theirs.emplace_back(copy, with_identity(*c.spawn, c));
        }
        pair(theirs, ours, &Copy::ours);
    }
    // Our server says ours died or was removed.
    void ours_gone(uint32_t key) {
        for (auto& [copy, c] : copies_) {
            if (c.ours == key) c.ours = 0;
            // Removed: it may load again under a new key. Killed: another of ours must not appear in its place.
            if (c.back == key && c.back_died != key) c.back = 0;
        }
    }
    // Called before ours_gone() for one that was killed.
    void ours_died(uint32_t key) {
        for (auto& [copy, c] : copies_) {
            if (c.back == key) c.back_died = key;
        }
    }
    bool hides(uint32_t key, uint64_t now) const {
        const auto c = copies_.find(copy_of(key));
        return c != copies_.end() && (!c->second.died_ms || now - c->second.died_ms < kAliveAfterMs);
    }
    uint32_t ours_of(uint32_t copy) const {  // 0: none
        const auto c = copies_.find(copy);
        return c == copies_.end() ? 0 : c->second.ours;
    }
    // Whether an enemy of ours that loads now may have to be hidden.
    bool any() const {
        return std::any_of(copies_.begin(), copies_.end(), [](const auto& c) { return c.second.stands(); });
    }

protected:  // people.h keeps a book of its own for townsfolk
    struct Copy {
        uint64_t identity = 0;       // 0: the host has not told us (an older build never does)
        std::optional<Spawn> spawn;  // set while it is in our client
        std::optional<Spawn> failed;
        uint32_t ours = 0;
        uint32_t back = 0;  // ours that stays, for the copy failed
        uint32_t back_died = 0;
        uint64_t died_ms = 0;
        bool stands() const { return identity && spawn && !died_ms; }
    };
    Copy* entry(uint32_t copy) {
        if (copies_.size() >= kMaxCopies && !copies_.count(copy)) {
            // One we were told about whose copy is not here makes room (its removal may have come first).
            const auto idle = std::find_if(copies_.begin(), copies_.end(), [](const auto& c) { return !c.second.spawn; });
            if (idle == copies_.end()) return nullptr;
            copies_.erase(idle);
        }
        return &copies_[copy];
    }
    uint32_t copy_of(uint32_t key) const {
        for (const auto& [copy, c] : copies_) {
            if (key && c.ours == key) return copy;
        }
        return 0;
    }
    static Spawn with_identity(Spawn s, const Copy& c) {
        s.identity = c.identity;  // its load came without its origin
        return s;
    }
    bool stays(uint32_t key) const {
        return std::any_of(copies_.begin(), copies_.end(), [&](const auto& c) { return key && c.second.back == key; });
    }
    // Nearest first, one for each: every pair of a copy in `theirs` and a free enemy of ours that `is` the same.
    void pair(const std::vector<std::pair<uint32_t, Spawn>>& theirs,
              const std::vector<std::pair<uint32_t, Spawn>>& ours, uint32_t Copy::*slot,
              std::optional<float> (*is)(const Spawn&, const Spawn&) = same) {
        const auto is_free = [&](uint32_t key) { return !copy_of(key) && !stays(key); };
        std::vector<std::tuple<float, uint32_t, uint32_t>> pairs;  // metres, copy, ours
        for (const auto& [copy, their] : theirs) {
            for (const auto& [key, spawn] : ours) {
                if (const auto d = is(their, spawn); d && is_free(key)) pairs.emplace_back(*d, copy, key);
            }
        }
        std::sort(pairs.begin(), pairs.end());
        for (const auto& [d, copy, key] : pairs) {
            if (Copy& c = copies_[copy]; !(c.*slot) && is_free(key)) c.*slot = key;
        }
    }
    std::map<uint32_t, Copy> copies_;
    std::vector<std::pair<proto::Vec3, uint64_t>> graves_;  // where a copy died, and when
};

// Room for one more in a record of our own enemies (key -> something with `seq` and `passer_by`) of at most `max`:
// the oldest goes, but never a camp's or the zone's for one that only passes by. False: no room for it.
template <class Map>
bool make_room(Map& ours, size_t max, bool passer_by) {
    if (ours.size() < max) return true;
    const auto out = std::min_element(ours.begin(), ours.end(), [](const auto& a, const auto& b) {
        return std::pair(!a.second.passer_by, a.second.seq) < std::pair(!b.second.passer_by, b.second.seq);
    });
    if (out == ours.end() || (passer_by && !out->second.passer_by)) return false;
    ours.erase(out);
    return true;
}

}  // namespace cdmp::enemy_twin
