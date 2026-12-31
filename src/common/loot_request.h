#pragma once
// The guest's rewards: the game messages behind them (loot_twin.h uses it).
// Pure logic, unit-tested.
//
// Every layout is build 1.0.0.4090's, read in its server's parsers.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include "common/move_parent.h"

namespace cdmp::loot {

using Bytes = std::vector<uint8_t>;

template <class T>
void put(Bytes& b, size_t at, const T& v) {
    std::memcpy(b.data() + at, &v, sizeof v);
}
template <class T>
T get(std::span<const uint8_t> b, size_t at) {
    T v;
    std::memcpy(&v, b.data() + at, sizeof v);
    return v;
}

// ---- what a copy's death is worth to us

inline constexpr float kLootDistance = 30.0f;
inline constexpr float kStoryDistance = 80.0f;  // a fight we are in: the host's quest enemies stay loaded up to here

struct Death {
    bool boss = false;        // a Boss, MiddleBoss or Unique variant
    bool here = false;        // it and we are in the world
    float distance = 0.0f;    // from us to it, metres
    bool hit = false;         // we hit it lately
    bool loot_on = false;     // [coop] guest_loot
    bool twins_work = false;  // our server makes the twins we ask for
    bool shared = false;      // quests are shared, and we are the guest
    bool native = false;      // our own world has the very same enemy...
    bool from_stage = false;  // ...and a quest stage put it there
    bool placed = false;      // ...and we know where it stands
};
struct Worth {
    bool loot = false;    // a twin made at its place gives its loot
    bool native = false;  // our own enemy dies too, with credit
    bool credit = false;  // the twin dies with credit: there is no enemy of our own to do it
};
inline Worth worth(const Death& d) {
    Worth w;
    if (d.boss || !d.here || !std::isfinite(d.distance)) return w;
    const bool earned = d.loot_on && d.hit && d.distance <= kLootDistance;
    w.native = d.native && (d.shared ? d.from_stage || d.hit || d.distance <= kStoryDistance : earned && !d.from_stage);
    // A blow moves its target to where it says it stands: a quest's enemy given back elsewhere can stop the quest.
    if (d.from_stage && !d.placed) w.native = false;
    // Our own enemy that lives on still has its loot to give.
    w.loot = earned && d.twins_work && (!d.native || w.native);
    // Never both: the experience of one enemy comes once.
    w.credit = w.loot && !d.native;
    return w;
}

// At most `max` in any `window_ms` (deaths come by the other player's word).
class Budget {
public:
    Budget(size_t max, uint64_t window_ms) : max_(max), window_ms_(window_ms) {}
    bool take(uint64_t now) {
        while (!taken_.empty() && now - taken_.front() >= window_ms_) taken_.pop_front();
        if (taken_.size() >= max_) return false;
        taken_.push_back(now);
        return true;
    }

private:
    size_t max_;
    uint64_t window_ms_;
    std::deque<uint64_t> taken_;
};

// Our server refuses a twin in silence (no Nak): none came for this many in a row = it makes none.
class TwinSupply {
public:
    bool works() const { return missing_ < kMissing; }
    void came() {
        if (works()) missing_ = 0;
    }
    // True once: when it is given up for the session.
    bool missed() { return works() && ++missing_ == kMissing; }

private:
    static constexpr int kMissing = 3;
    int missing_ = 0;
};

// ---- requests

// SpawnCharacterCheatReq. +0x34 = "a place is given" (0: refused), then the spawn reason (Cheat).
inline Bytes spawn_request(uint32_t variant, const float pos[3]) {
    Bytes b(58);
    put(b, 0x00, variant);
    std::memcpy(b.data() + 0x0C, pos, 12);
    const float one = 1.0f;
    for (size_t at : {0x24, 0x28, 0x2C, 0x30}) put(b, at, one);  // no rotation, scale 1
    b[0x34] = 1;
    b[0x35] = 33;
    return b;
}

inline constexpr uint32_t kStatHp = 0x000F4240;
// VaryStatCheatReq: down to 1 % of its maximum (its HP is not known here).
inline Bytes weaken_request(uint32_t key) {
    Bytes b(15);
    put(b, 0, key);
    put(b, 4, kStatHp);
    put(b, 9, int32_t{1});
    b[13] = 1;  // the value is a percentage
    return b;
}
// VaryStatCheatReq: `points` HP less.
inline Bytes lower_request(uint32_t key, int32_t points) {
    Bytes b(15);
    put(b, 0, key);
    put(b, 4, kStatHp);
    put(b, 9, -points);
    return b;
}

// AttackByCollisionReq: our server makes this projectile, ours, at that place (7 HP, invisible).
inline constexpr uint32_t kProjectile = 0xF2EE2678;
inline Bytes projectile_request(uint32_t victim, uint32_t own, const float at[3]) {
    Bytes b(44);
    put(b, 0, victim);
    put(b, 4, own);
    std::memcpy(b.data() + 12, at, 12);
    put(b, 32, 1.0f);  // direction (0, 0, 1)
    put(b, 36, kProjectile);
    return b;
}
// CreateProjectileAck: the index of that projectile (owner | index = its name). Its first part holds its kind, a second
// key (0 for a collision), its owner and the index (+0x6E, +0x72, +0x76, +0x7A on 4090); offsets moved between builds,
// so they are looked for.
inline std::optional<uint32_t> created_projectile(std::span<const uint8_t> ack, uint32_t own) {
    for (size_t at = 0; at < 0x80 && at + 16 <= ack.size(); ++at) {
        if (get<uint32_t>(ack, at) == kProjectile && get<uint32_t>(ack, at + 4) == 0 && get<uint32_t>(ack, at + 8) == own) {
            return get<uint32_t>(ack, at + 12);
        }
    }
    return std::nullopt;
}
// OnHitProjectileReq: it hit `victim`.
inline Bytes projectile_hit(uint32_t index, uint32_t own, uint32_t victim, const float at[3]) {
    Bytes b(28);
    put(b, 0, own);
    put(b, 4, index);
    put(b, 8, own);
    put(b, 12, victim);
    std::memcpy(b.data() + 16, at, 12);
    return b;
}

// ---- DoFrameEventReq: u8 4 | u32 attacker | its MoveData and history | accessor (what hits: 13 B an action's event,
// 24 B a projectile) | u16 tag and its data | n entries: u32 target | the target's MoveData | ...
inline constexpr size_t kAccessor = 0x1FB;
inline constexpr size_t kEntry = 720;
inline constexpr size_t kMaxEntries = 30;  // the server's own limit
inline constexpr size_t kEntryPlace = move_parent::kEnd - 12;  // where the server puts the target
inline constexpr size_t kEntryRot = kEntryPlace - 16;
inline constexpr size_t kEntryPoint = 0xE6;  // of the impact

struct Blow {
    bool action = false;  // an action's event (melee), not a projectile's
    size_t tail = 0;      // offset of the tag
    size_t entries = 0;   // offset of the first entry
    size_t count = 0;
};
// nullopt: not exactly a blow as this build writes it (nothing is built from it then).
inline std::optional<Blow> read_blow(std::span<const uint8_t> p) {
    if (p.size() < kAccessor + 1 || p[0] != 4 || p[kAccessor] > 1) return std::nullopt;
    Blow b;
    b.action = p[kAccessor] == 0;
    b.tail = kAccessor + (b.action ? 13 : 24);
    if (p.size() < b.tail + 2) return std::nullopt;
    const uint16_t tag = get<uint16_t>(p, b.tail);
    b.entries = b.tail + 2 + (tag == 0 ? 141 : tag == 1 ? 235 : tag <= 3 ? 4 : tag == 4 ? 12 : 0);
    if (p.size() <= b.entries || (p.size() - b.entries) % kEntry) return std::nullopt;
    b.count = (p.size() - b.entries) / kEntry;
    if (b.count > kMaxEntries) return std::nullopt;
    return b;
}
inline uint32_t blow_target(std::span<const uint8_t> p, const Blow& b, size_t i) {
    return get<uint32_t>(p, b.entries + i * kEntry);
}

// The blow with `victim` as its only target. The server puts a target where the blow says it stands, so `pos` is
// where it is in OUR world.
inline Bytes aim_blow(std::span<const uint8_t> p, const Blow& b, uint32_t victim, const float pos[3]) {
    Bytes out(p.begin(), p.begin() + b.entries + kEntry);
    put(out, b.entries, victim);
    uint8_t* e = out.data() + b.entries;
    std::memcpy(e + move_parent::kWorldPos, pos, 12);
    if (move_parent::has_parent(out, b.entries)) {  // the horse or player the copy was fighting on: not here
        move_parent::flatten(out, b.entries, nullptr);
        std::memcpy(e + kEntryRot, e + move_parent::kWorldRot, 16);
    } else {
        std::memcpy(e + move_parent::kLocalPos, pos, 12);
    }
    std::memcpy(e + kEntryPlace, pos, 12);
    const float point[3] = {pos[0], pos[1] + 1.0f, pos[2]};
    std::memcpy(e + kEntryPoint, point, 12);
    return out;
}
// The same, dealt by our projectile `index` instead: u8 1 | owner | index | ProjectileInfo | u8 | u32 | u8 (its first
// and only event) | shooter | u8.
inline Bytes aim_projectile(std::span<const uint8_t> p, const Blow& b, uint32_t index, uint32_t own, uint32_t victim,
                            const float pos[3]) {
    const Bytes aimed = aim_blow(p, b, victim, pos);
    Bytes accessor(24);
    accessor[0] = 1;
    put(accessor, 1, own);
    put(accessor, 5, index);
    put(accessor, 9, kProjectile);
    put(accessor, 19, own);
    Bytes out(aimed.begin(), aimed.begin() + kAccessor);
    put(out, 1, own);  // the blow may be from before our own key changed
    out.insert(out.end(), accessor.begin(), accessor.end());
    out.insert(out.end(), aimed.begin() + b.tail, aimed.end());
    return out;
}

// ---- answers

// VaryHPAck: true = `hp` (x1000) is what is left after weaken_request, not an older value.
inline bool weakened_hp(std::span<const uint8_t> ack, int64_t& hp) {
    if (ack.size() < 0x20 || get<uint32_t>(ack, 4) != kStatHp) return false;
    hp = get<int64_t>(ack, 8);
    const int64_t max = get<int64_t>(ack, 0x18);
    return hp > 0 && max > 0 && hp <= max / 100 + 100;
}
// NotifyHandleDeadAck: it died of a normal blow of ours. Only then our server gives experience and counts the kill.
inline bool died_by_us(std::span<const uint8_t> ack, uint32_t own) {
    return ack.size() >= 9 && own && get<uint32_t>(ack, 4) == own && ack[8] == 8;
}

// ---- killing one enemy of our server with credit

enum class Way : uint8_t { Blow, Projectile };
inline const char* way_name(Way w) { return w == Way::Blow ? "our own blow" : "a projectile of ours"; }

// Which ways are worth their time, this session.
class Ways {
public:
    bool worth_it(Way w) const { return of(w).worked || of(w).tried < kTries; }
    void tried(Way w) { ++of(w).tried; }
    void worked(Way w) { ++of(w).worked; }
    int tries(Way w) const { return of(w).tried; }

private:
    static constexpr int kTries = 8;  // a blow is often just too late: a few misses prove nothing
    struct Count {
        int tried = 0, worked = 0;
    };
    Count& of(Way w) { return count_[static_cast<size_t>(w)]; }
    const Count& of(Way w) const { return count_[static_cast<size_t>(w)]; }
    Count count_[2];
};

// Down to 1 HP, one way after the other, KillCheatReq last (loot but no credit). All over in kOverMs: our own enemy
// is given back to our client 5 s after the copy died.
class Kill {
public:
    enum class Do : uint8_t { Nothing, Weaken, Lower, Blow, Projectile, Cheat, Over };
    static constexpr uint64_t kOverMs = 4000, kWayMs = 600, kHpWaitMs = 150, kCheatAgainMs = 600;

    // `cheat_ms`: when to give up on credit (0 = never: it is left alive).
    Kill(uint64_t now, uint64_t cheat_ms) : start_(now), cheat_ms_(cheat_ms) {}

    // The next thing to send; call it until Nothing or Over.
    Do next(uint64_t now, bool can_blow, bool can_shoot) {
        const uint64_t age = now > start_ ? now - start_ : 0;  // started by another thread, maybe just after `now`
        if (dead_ || age >= kOverMs) return Do::Over;
        if (!weakened_) {
            weakened_ = true;
            weak_ms_ = now;
            return Do::Weaken;
        }
        if (cheat_ms_ && age >= cheat_ms_) {
            if (cheat_sent_ms_ && now < cheat_sent_ms_ + kCheatAgainMs) return Do::Nothing;
            cheat_sent_ms_ = now;
            return Do::Cheat;
        }
        if (points_ > 0 && !lowered_) {
            lowered_ = true;
            return Do::Lower;
        }
        if (!ready(now) || (way_ms_ && now < way_ms_ + kWayMs)) return Do::Nothing;
        if (!blew_) {
            blew_ = true;
            if (can_blow) {
                way_ms_ = now;
                last_ = Way::Blow;
                return Do::Blow;
            }
        }
        if (!shot_ && can_shoot) {
            shot_ = true;
            way_ms_ = now;
            last_ = Way::Projectile;
            return Do::Projectile;
        }
        return Do::Nothing;
    }
    // Weak enough for a blow to kill it.
    bool ready(uint64_t now) const { return weakened_ && !dead_ && (lowered_ || now >= weak_ms_ + kHpWaitMs); }
    // How far to lower it (Do::Lower): to 1 HP, never to 0 (that leaves it stunned, and gives no experience).
    int32_t points() const { return points_; }
    void on_hp(int64_t hp) {
        if (weakened_ && !lowered_) points_ = static_cast<int32_t>(std::min<int64_t>(hp / 1000 - 1, std::numeric_limits<int32_t>::max()));
    }
    // The next real blow of ours was given to it as well.
    void on_blow() { last_ = Way::Blow; }
    void on_dead() { dead_ = true; }
    bool dead() const { return dead_; }
    Way last_way() const { return last_; }

private:
    uint64_t start_, cheat_ms_;
    uint64_t weak_ms_ = 0, way_ms_ = 0, cheat_sent_ms_ = 0;
    int32_t points_ = 0;
    bool weakened_ = false, lowered_ = false, blew_ = false, shot_ = false, dead_ = false;
    Way last_ = Way::Blow;
};

}  // namespace cdmp::loot
