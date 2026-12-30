#pragma once
// Riders and tower archers both worlds have: wire format and rules (pair_share.h uses it).
// Pure logic, unit-tested.
//
// Each side tells the other about its own ones near it: the whole list, again whenever it changes
// (RelKind::Pair, reliable), so a message lost, repeated or late changes nothing. Two of them, one in
// each world, are a pair from the moment both are seen alive with both players near.
//
// Wire: u8 n | n x { u64 identity | u32 life | i64 dealt | u8 dead }.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/enemy_load.h"

namespace cdmp::pairs {

inline constexpr float kNearM = 150.0f;               // the enemy zone's radius ([coop] suppress_radius_m)
inline constexpr size_t kMaxEntries = 64;             // in one message
inline constexpr size_t kEntryBytes = 21;
inline constexpr int64_t kMaxDealt = 10'000'000'000;  // 10 million HP, x1000
inline constexpr size_t kMaxMine = 256;
inline constexpr uint32_t kStepMs = 100;              // a look at them, and at most one message, this often
inline constexpr uint32_t kFallenMs = 60'000;         // a death is told for this long
inline constexpr uint32_t kAnswerMs = 4'000;          // the sniffer drops a request after 3 s: it is not coming
inline constexpr uint32_t kFinishAgainMs = 5'000;     // still alive after a finishing hit: another one,
inline constexpr int kFinishTries = 3;                // up to this many
inline constexpr int kOrders = 4;                     // requests in one step: the queue to our server holds 16
inline constexpr double kFinishBurst = 4, kFinishPerS = 0.5;  // however many the other side says fell
inline constexpr uint32_t kAloneMs = 10'000;          // why one has no pair: one line this often

// ---- which ones

// A person of our world, from its load.
struct Subject {
    uint64_t identity = 0;          // the spawn it comes from, the same in both worlds; 0: not one to share
    const char* refused = nullptr;  // it is a hostile rider or archer, but not ours to touch: why
    std::string label;              // for the log
};

// Hostile by the game's own tables (the same on both PCs) and loaded on a mount or in a tower: those the
// relay does not copy. Getting off later changes nothing. `type_of(key)`: the record type of an actor
// loaded before (the mount or the tower always is), 0 if unknown.
template <class TypeOf>
Subject classify(std::span<const uint8_t> load, TypeOf type_of) {
    const auto h = enemy_load::read_head(load);
    if (!h || h->type != 3 || !enemy_load::is_table_hostile_faction(h->faction)) return {};
    const auto tail = enemy_load::parse_tail(load);
    const uint8_t on = tail && tail->parent ? type_of(tail->parent) : uint8_t{0};
    if (on != 5 && on != 7) return {};
    const auto at = enemy_load::last_transform(load);
    Subject s;
    s.label = std::format("{} \"{}\" (type {}, 0x{:08X}, from {:.0f}, {:.0f})", on == 5 ? "rider" : "archer",
                          enemy_load::name(load), h->variant, h->key, at ? at->pos.x : 0.0f, at ? at->pos.z : 0.0f);
    // Node and faction events too: nothing is hidden here, each world plays its own.
    const auto check = enemy_load::zone_check(load, {.caution = true});
    if (check.verdict != enemy_load::Verdict::FollowParent) {
        s.refused = check.why;
    } else if (!at) {
        s.refused = "its load does not say where it stands";
    } else {
        // Without its variant: each world draws its own for the same spot (one tower's archer was 50051 in
        // one session and 50009 in another: ids-enemigos-verificacion.md sections 2.2 and 4.3).
        std::vector<uint8_t> same(load.begin(), load.end());
        std::memset(same.data() + 0x18, 0, 4);
        s.identity = enemy_load::spawn_identity(same);
        // One camp slot or template sends out many, each to a place of its own (sections 4.3 and 4.4). A tower
        // stands still, so its 10 m square tells them apart. A rider loads wherever it is by then, up to 20 m
        // off (section 3.2): by its spawn alone, and two from the same one have no pair (Book::twin).
        if (on == 7) {
            const auto cell = [](float v) { return static_cast<uint32_t>(static_cast<int32_t>(std::floor(v / 10.0f))); };
            s.identity ^= ((uint64_t{cell(at->pos.x)} << 32) | cell(at->pos.z)) * 0x9E3779B97F4A7C15ull;
        }
    }
    return s;
}

// ---- what we tell each other

struct Entry {
    uint64_t identity = 0;
    uint32_t life = 0;  // the sender's own count of them: a respawn is another one
    int64_t dealt = 0;  // HP x1000 the sender's player took off it so far
    bool dead = false;
    bool operator==(const Entry&) const = default;
};

inline std::vector<uint8_t> encode(const std::vector<Entry>& list) {
    std::vector<uint8_t> b(1 + list.size() * kEntryBytes);
    b[0] = static_cast<uint8_t>(list.size());
    uint8_t* p = b.data() + 1;
    for (const Entry& e : list) {
        std::memcpy(p, &e.identity, 8);
        std::memcpy(p + 8, &e.life, 4);
        std::memcpy(p + 12, &e.dealt, 8);
        p[20] = e.dead;
        p += kEntryBytes;
    }
    return b;
}

// By identity; nullopt for anything we would not send ourselves.
inline std::optional<std::map<uint64_t, Entry>> decode(const std::vector<uint8_t>& b) {
    if (b.empty() || b[0] > kMaxEntries || b.size() != 1 + b[0] * kEntryBytes) return std::nullopt;
    std::map<uint64_t, Entry> list;
    for (const uint8_t* p = b.data() + 1; p < b.data() + b.size(); p += kEntryBytes) {
        Entry e;
        std::memcpy(&e.identity, p, 8);
        std::memcpy(&e.life, p + 8, 4);
        std::memcpy(&e.dealt, p + 12, 8);
        e.dead = p[20] != 0;
        if (!e.identity || !e.life || e.dealt < 0 || e.dealt > kMaxDealt || p[20] > 1) return std::nullopt;
        if (!list.emplace(e.identity, e).second) return std::nullopt;
    }
    return list;
}

// ---- the damage on one of ours

// Our server is asked for one change at a time, and the drop that answers it never counts as our
// player's: nothing the other player did goes back to them.
struct Ledger {
    int64_t hp = -1;      // x1000, as our server last said; -1: it only says so when it changes
    int64_t dealt = 0;    // by our player: what we tell
    int64_t applied = 0;  // how far ours has followed their total, with what is asked for
    int64_t asked = 0;    // the request under way (below 0: HP given back)
    uint32_t asked_ms = 0;
    bool nobody = false;  // our server named nobody for a request: a drop as big that names us is a blow

    void on_hp(int64_t to, int64_t max, bool by_us) {
        const int64_t lost = (hp < 0 ? max : hp) - to;
        hp = to;
        if (asked && lost == asked && !(by_us && nobody)) {
            asked = 0;
            nobody = !by_us;
        } else if (by_us && lost > 0) {
            dealt = std::min(dealt + lost, kMaxDealt);
        }
    }
    // What to take off now to follow `total`, 1 HP or more: at least 1 HP stays, and while its HP is not
    // known only 1 HP goes, for the answer to tell it. A blow of ours landing in the same instant can still
    // leave it standing at 0 HP (pieza4-dano-servidor.md section 2.d): our next one kills it, or Book::follow.
    int64_t due(int64_t total) const {
        const int64_t n = std::min(total - applied, hp < 0 ? 1000 : hp - 1000);
        return n >= 1000 ? n : 0;
    }
    void took(int64_t x1000, uint32_t now) { applied += x1000, asked = x1000, asked_ms = now; }
    // A request is under way; one that got no answer never reached our server, and is asked again.
    bool waiting(uint32_t now) {
        if (asked && now - asked_ms >= kAnswerMs) applied -= std::exchange(asked, 0);
        return asked != 0;
    }
};

// ---- the pairs

class Book {
public:
    struct Near {
        bool us = false, them = false;  // within kNearM of our player; of the other player's copy
    };

    // Our own world.
    void on_load(uint32_t key, const Subject& s) {
        mine_.erase(key);
        if ((!s.identity && !s.refused) || mine_.size() >= kMaxMine) return;
        Mine& m = mine_[key];
        m.identity = s.identity;
        m.refused = s.refused;
        m.label = s.label;
        m.life = ++lives_;
    }
    void on_hp(uint32_t key, int64_t hp, int64_t max, bool by_us) {
        if (auto m = mine_.find(key); m != mine_.end()) m->second.ledger.on_hp(hp, max, by_us);
    }
    void on_dead(uint32_t key) {
        if (auto m = mine_.find(key); m != mine_.end()) m->second.dead = true;
    }
    // Unloaded. One that died near us is still told for a while.
    void on_removed(uint32_t key) {
        if (auto m = mine_.find(key); m != mine_.end() && !(m->second.dead && m->second.nearby.us)) mine_.erase(m);
    }
    void on_world_loading() { mine_.clear(); }

    // The other player's list; false: garbage, the last good one stays.
    bool on_message(const std::vector<uint8_t>& b) {
        auto list = decode(b);
        if (!list) return false;
        theirs_ = std::move(*list);
        return true;
    }
    // Link lost or another player: nothing of theirs is known, and what we told is to be told again. The
    // pairs stay: if the same two come back, they catch up; another player's have other lives.
    void forget_partner() {
        theirs_.clear();
        told_.reset();
    }

    // What to tell, if it changed.
    std::optional<std::vector<uint8_t>> report() {
        std::vector<Entry> list;
        for (const auto& [key, m] : mine_) {
            // One we finish is out of it: its death would finish the next one theirs sends from that spot.
            if (m.refused || m.finishes || !m.nearby.us || twin(key, m) || list.size() == kMaxEntries) continue;
            list.push_back({m.identity, m.life, m.ledger.dealt, m.dead});
        }
        if (told_ == list) return std::nullopt;
        told_ = list;
        return encode(list);
    }

    // Every kStepMs. `ready`: both players are up and our game runs. `game` does it: Near near_of(key);
    // bool hurt(key, x1000) and bool finish(key), false = not possible now; tell(label, text) = the log.
    template <class Game>
    void step(uint32_t now, bool ready, Game& game) {
        finishes_ = std::min(kFinishBurst, finishes_ + (now - step_ms_) * kFinishPerS / 1000.0);
        step_ms_ = now;
        orders_ = kOrders;
        for (auto it = mine_.begin(); it != mine_.end();) {
            Mine& m = it->second;
            if (!m.dead) {
                m.nearby = game.near_of(it->first);
                m.alive_ms = now;
                // Our server may stand still too: what is under way is answered when it goes on, not lost.
                if (!ready) m.ledger.asked_ms = now;
            } else if (now - m.alive_ms > kFallenMs) {
                it = mine_.erase(it);
                continue;
            } else if (!m.fell) {
                m.fell = true;
                if (m.their_life) game.tell(m.label, m.finishes ? "finished: it fell too" : "fell: the other player's is next");
            }
            ++it;
        }
        for (auto& [key, m] : mine_) {
            if (m.dead || !m.nearby.us) continue;
            const auto t = theirs_.find(m.identity);
            const char* alone = m.refused            ? m.refused
                                : twin(key, m)       ? "two of ours come from the same spot"
                                : !m.nearby.them     ? "the other player is not near it"
                                : t == theirs_.end() ? "the other player has none from that spot near them, or two"
                                : t->second.dead && t->second.life != m.their_life ? "theirs had already fallen"
                                                                                   : nullptr;
            if (!alone) {
                follow(key, m, t->second, now, ready, game);
            } else if (alone != m.alone && (!alone_ms_ || now - alone_ms_ >= kAloneMs)) {
                m.alone = alone;
                alone_ms_ = now;
                game.tell(m.label, std::string("no pair: ") + alone);
            }
        }
    }

private:
    struct Mine {
        uint64_t identity = 0;
        const char* refused = nullptr;
        std::string label;
        uint32_t life = 0;
        bool dead = false;
        bool fell = false;            // its death was noticed by step
        uint32_t alive_ms = 0;        // the last step it was alive
        Near nearby;
        Ledger ledger;
        uint32_t their_life = 0;      // the one it is paired with
        bool shared = false;          // some damage of theirs reached it
        bool at_zero = false;         // at 0 HP in the last step too
        int finishes = 0;             // finishing hits sent
        uint32_t finish_ms = 0;
        const char* alone = nullptr;  // the last reason told
    };

    // Another of ours comes from the same spot: which one the other player means cannot be told, so
    // neither has a pair. Of two that died the later one counts.
    bool twin(uint32_t key, const Mine& m) const {
        return std::any_of(mine_.begin(), mine_.end(), [&](const auto& o) {
            return o.first != key && o.second.identity == m.identity &&
                   (!o.second.dead || (m.dead && o.second.life > m.life));
        });
    }

    template <class Game>
    void follow(uint32_t key, Mine& m, const Entry& e, uint32_t now, bool ready, Game& game) {
        if (m.their_life != e.life) {
            if (m.finishes) return;
            m.their_life = e.life;
            m.ledger.applied = e.dealt;  // what they did before we were in it together stays theirs
            m.shared = false;
            m.alone = nullptr;
            game.tell(m.label, "paired with the other player's");
        }
        // Not on top of a request under way: both could add up to its last HP.
        if (!ready || !orders_ || m.ledger.waiting(now)) return;
        // Theirs fell and ours stands at 0 HP, where a finishing hit does nothing: 1 HP back. Not at once: a
        // blow that did kill it says 0 HP an instant before its death.
        const bool again = std::exchange(m.at_zero, m.ledger.hp == 0);
        if (m.at_zero && e.dead) {
            if (again && game.hurt(key, -1000)) m.ledger.took(-1000, now), --orders_;
            return;
        }
        // A finishing hit needs its HP, which the game only says when it changes: 1 HP first.
        if (e.dead && m.ledger.hp >= 0) {
            if (m.finishes && now - m.finish_ms < kFinishAgainMs) return;
            if (m.finishes == kFinishTries) {
                ++m.finishes;
                game.tell(m.label, "still alive after the finishing hits: left as it is");
            }
            if (m.finishes >= kFinishTries || finishes_ < 1 || !game.finish(key)) return;
            finishes_ -= 1;
            --orders_;
            ++m.finishes;
            m.finish_ms = now;
            game.tell(m.label, "the other player's fell: a finishing hit on ours");
            return;
        }
        const int64_t behind = e.dead ? 1000 : e.dealt - m.ledger.applied;
        const int64_t hurt = m.ledger.due(m.ledger.applied + behind);
        if (!hurt || !game.hurt(key, hurt)) return;
        m.ledger.took(hurt, now);
        --orders_;
        if (!m.shared && !e.dead) {
            m.shared = true;
            game.tell(m.label, std::format("first shared damage: {:.1f} hp by the other player", behind / 1000.0));
        }
    }

    std::map<uint32_t, Mine> mine_;     // by actor key
    std::map<uint64_t, Entry> theirs_;  // by identity
    std::optional<std::vector<Entry>> told_;
    uint32_t lives_ = std::random_device{}() >> 1;  // theirs are not taken for those of their last session
    uint32_t alone_ms_ = 0;
    double finishes_ = kFinishBurst;    // finishing hits we may send now
    int orders_ = 0;                    // requests left in this step
    uint32_t step_ms_ = 0;
};

}  // namespace cdmp::pairs
