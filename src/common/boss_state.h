#pragma once
// Shared boss fights (mod/net/boss_share.h): what the two games tell each other
// and the rules. Each of us has a boss of our own, of the same stage, and what
// either player takes off theirs comes off the other's too.
//
// - Told: only what our own player dealt natively, i.e. HP our boss lost to our
//   player AND the game's damage receipt for it (OnPostBuffDamagedAck). What we
//   inject for the other player makes no receipt (pieza4-capturas.md), so it can
//   never come back as an echo.
// - Told as the running total of this fight, in shares of the boss's maximum:
//   loss, repeats and reordering change nothing, and the maxima may differ.
// - A fight begins with the first blow either way and has an id. A boss that is
//   loaded again or recovers is out of it, and the old totals with it; the next
//   blow begins another fight, which joins the other player's at their HP (down
//   only) if they are still at it.
// - Ours is never taken below its last bit (floor_hp): it has to fall to a native
//   hit, so that its stage ends by itself.
// - Theirs fell: ours is brought to its last bit and hit natively, phase after
//   phase, until its own stage is done with it. A win counts for our next try too.
//
// Wire (RelKind::Boss, reliable): u8 n | n x { u32 stage | u32 character | u32
// spawn | u32 fight | u32 with | u32 dealt | u32 hp (millionths of its maximum) |
// u8 flags | u8 length | name }: all the sender has to tell, every time.
// Pure logic, unit-tested.
//
// Build 4090: the stage's place in a load is not known, so it is searched for (found_stage) and believed only once
// our own game has started a sequence of that name (Fights::on_found).

#include <algorithm>
#include <climits>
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

#include "common/coop_scaling.h"
#include "common/enemy_load.h"

namespace cdmp::boss {

enum Flag : uint8_t {
    kFighting = 1,  // blows went either way lately
    kCutscene = 2,  // the sender's game is in a cutscene
    kDown = 4,      // the sender's player died and has not struck it since: it may be about to recover
    kFallen = 8,    // beaten: dead, or its stage went on without it at its last bit
    kGone = 16,     // not there any more: another phase's actor, or they left
};
inline constexpr uint8_t kKnownFlags = 31;
inline constexpr size_t kMaxReports = 8, kMaxName = 40, kReportSize = 30;

struct Boss {
    uint32_t stage = 0, variant = 0, sub = 0;
    auto operator<=>(const Boss&) const = default;
};
// One boss of the sender's, in a fight with its player.
struct Report : Boss {
    uint32_t fight = 0;  // never 0
    uint32_t with = 0;   // the receiver's fight it is shared with, as it was when this one ended (0: none)
    double dealt = 0;    // by the sender's own player in this fight (1 = the whole maximum)
    double hp = 1;       // what will be left once all the receiver dealt is off it
    uint8_t flags = 0;
    std::string name;
    bool over() const { return (flags & (kFallen | kGone)) != 0; }
};

inline uint32_t to_wire(double share) {
    return static_cast<uint32_t>(std::llround(std::clamp(share, 0.0, 4000.0) * 1e6));
}

inline std::vector<uint8_t> encode(const std::vector<Report>& list) {
    std::vector<uint8_t> b{static_cast<uint8_t>(std::min(list.size(), kMaxReports))};
    for (size_t i = 0; i < b[0]; ++i) {
        const Report& r = list[i];
        const uint32_t head[7] = {r.stage, r.variant, r.sub, r.fight, r.with, to_wire(r.dealt), to_wire(r.hp)};
        const auto* p = reinterpret_cast<const uint8_t*>(head);
        const size_t n = std::min(r.name.size(), kMaxName);
        b.insert(b.end(), p, p + sizeof head);
        b.push_back(r.flags);
        b.push_back(static_cast<uint8_t>(n));
        b.insert(b.end(), r.name.begin(), r.name.begin() + static_cast<std::ptrdiff_t>(n));
    }
    return b;
}

inline std::optional<std::vector<Report>> decode(const std::vector<uint8_t>& b) {
    if (b.empty() || b[0] > kMaxReports) return std::nullopt;
    std::vector<Report> list(b[0]);
    size_t at = 1;
    for (Report& r : list) {
        if (b.size() - at < kReportSize) return std::nullopt;
        uint32_t head[7];
        std::memcpy(head, b.data() + at, sizeof head);
        r.stage = head[0], r.variant = head[1], r.sub = head[2], r.fight = head[3], r.with = head[4];
        r.dealt = head[5] / 1e6, r.hp = head[6] / 1e6;
        r.flags = b[at + 28];
        const size_t n = b[at + 29];
        at += kReportSize;
        if (!r.fight || r.hp > 1 || r.flags > kKnownFlags || n > kMaxName || n > b.size() - at) return std::nullopt;
        for (; r.name.size() < n; ++at) {
            if (b[at] < 0x20 || b[at] > 0x7E) return std::nullopt;
            r.name.push_back(static_cast<char>(b[at]));
        }
    }
    if (at != b.size()) return std::nullopt;
    return list;
}

inline constexpr uint64_t kReportMs = 250;     // at most one message this often
inline constexpr uint64_t kRepeatMs = 2000;    // the same again: their sharing may start a moment after ours
inline constexpr uint64_t kBatchMs = 500;      // a blow's HP and its receipt come in one batch, in either order
inline constexpr uint64_t kAskedMs = 4000;     // the sniffer drops an injection after 3 s: it is not coming
inline constexpr uint64_t kHitGapMs = 250;     // one injection per boss this often...
inline constexpr int64_t kHitParts = 20;       // ...of at most 1/20 of its maximum
inline constexpr uint64_t kFightMs = 60000;    // no blow for this long: not fighting (nothing is applied)
inline constexpr uint64_t kQuietMs = 20000;    // full again after this long without a blow: it recovered
inline constexpr uint64_t kSteadyMs = 3000;    // they still fight this long after we began: not the same wipe
inline constexpr uint64_t kFinishGapMs = 4000;  // guest_hits_finish takes no second one within 3.5 s
inline constexpr int kFinishTries = 3;         // for each phase
inline constexpr uint64_t kSettleMs = 10000;   // quiet at its last bit this long after a scene: beaten
inline constexpr uint64_t kWonMs = 1800000;    // a win of theirs counts for a new try of ours this long
inline constexpr uint64_t kBetweenMs = 30000;  // from one phase's actor to the next
inline constexpr uint64_t kLingerMs = 180000;  // how a fight ended is told this long (a link lost meanwhile)
inline constexpr uint64_t kCutsceneMs = 300000;
inline constexpr uint64_t kCutStartMs = 3000;  // the stage's step into a cutscene, and blows on their way, come this late
inline constexpr size_t kMaxTracked = 256;
inline constexpr size_t kMaxSequences = 4096;  // names of sequences our game has started

// The stage that placed this actor, from its load (T0+1043): the hash of the stage's name, the same in both
// games, and an id. enemy_load::origin() only knows the ids of the ambient stages, 0x2...; a quest's should
// count from 0 (the top 3 bits are its type, 0 to 2) but no load of one was ever captured: all of them pass.
struct Stage {
    uint32_t hash = 0, id = 0;
};
inline std::optional<Stage> stage_of(std::span<const uint8_t> load) {
    const auto t0 = enemy_load::t0_offset(load);
    if (!t0 || *t0 + 1051 > load.size()) return std::nullopt;
    if (enemy_load::origin(load).kind == enemy_load::OriginKind::Schedule) return std::nullopt;  // open world
    Stage s;
    std::memcpy(&s.hash, load.data() + *t0 + 1043, 4);
    std::memcpy(&s.id, load.data() + *t0 + 1047, 4);
    if (!s.hash || !s.id || s.id >> 29 > 2) return std::nullopt;
    return s;
}
// 4090: the sequence that enemy_load::origin() finds by search, its name's hash and element id. A search can take
// other bytes for one: see Fights::on_found.
inline std::optional<Stage> found_stage(std::span<const uint8_t> load) {
    const auto o = enemy_load::origin(load);
    if (o.kind != enemy_load::OriginKind::Sequence) return std::nullopt;
    return Stage{o.id, o.sub};
}

// Something for the game to do, outside of any lock.
struct Order {
    uint32_t key = 0;
    int32_t hp = 0;  // to take off this boss of ours; 0: a native hit must finish it
};
// The other player's boss, for the overlay.
struct Bar {
    std::string name;
    float hp = 1;
    bool cutscene = false;
    bool operator==(const Bar&) const = default;
};

// Our own bosses and what the other player told of theirs. HP and damage x1000, times in ms.
class Fights {
public:
    explicit Fights(uint32_t seed) : rng_(seed | 1) {}

    // [coop] enemy_hp_scale: their blows take 1/k off ours, or together we would halve the fight.
    void set_scale(float k) { scale_ = coop_scaling::clamp_scale(k); }

    // ---- what our own game says
    // A boss or unique of ours that no copy may stand in for (enemy_twin::own_spawn), as every one a quest or scene
    // brought in on 4090: the host's copy of that character waits, and while blows go between it and our player so do
    // the host's quest steps. Whether anything about it is shared is on_found's business.
    // shortcut: a named enemy of ours that is no quest's boss counts the same; until a 4090 load says which is which.
    void on_kept(uint32_t key, uint32_t variant) {
        if (kept_.size() < kMaxTracked || kept_.count(key)) kept_[key] = variant;
    }

    // One whose stage was searched for (found_stage): shared from when our game has started a sequence of that name,
    // which comes a moment after the load, so bytes taken for a stage never tie two different fights together.
    // Call on_kept for it too.
    void on_found(uint32_t key, uint32_t stage, uint32_t variant, uint32_t sub, std::string name, uint64_t now) {
        if (sequences_.count(stage)) return on_load(key, stage, variant, sub, std::move(name), now);
        if (waiting_.size() < kMaxTracked || waiting_.count(key)) {
            waiting_[key] = {{stage, variant, sub}, std::move(name)};
        }
    }
    // Our game started a sequence (PrepareSequencerAck): the hash of its name.
    // shortcut: after kMaxSequences different ones in a run no new one counts, and its boss stays each player's own.
    void on_sequence(uint32_t hash, uint64_t now) {
        if (sequences_.size() < kMaxSequences) sequences_.insert(hash);
        if (!sequences_.count(hash)) return;
        for (auto it = waiting_.begin(); it != waiting_.end();) {
            if (it->second.stage != hash) {
                ++it;
                continue;
            }
            const uint32_t key = it->first;
            Waiting w = std::move(it->second);
            it = waiting_.erase(it);  // before on_load, which may look in here
            on_load(key, w.stage, w.variant, w.sub, std::move(w.name), now);
        }
    }

    void on_load(uint32_t key, uint32_t stage, uint32_t variant, uint32_t sub, std::string name, uint64_t now) {
        if (const Own* b = find(key)) {
            if (b->variant == variant && !b->dead) return;  // the same one told again
            on_removed(key, now);
        }
        forget(now);
        if (mine_.size() >= kMaxTracked) return;
        Own b;
        b.key = key, b.stage = stage, b.variant = variant, b.sub = sub, b.name = std::move(name);
        if (met_.size() < kMaxTracked && met_.insert({stage, variant}).second) {
            note("our game has {}, character {}, of stage 0x{:08X} ({})", tag(b), variant, stage, sub);
        }
        mine_.push_back(std::move(b));
    }

    // `left`: a loading screen or the distance took it, not its stage.
    void on_removed(uint32_t key, uint64_t now, bool left = false) {
        kept_.erase(key);
        waiting_.erase(key);
        Own* b = find(key);
        if (!b) return;
        // A boss whose stage keeps it from dying just goes at its last bit when it is beaten, some behind a
        // loading screen after their last scene.
        if (b->alive() && b->f.id && at_floor(*b) && !b->f.we_died && (!left || b->f.scene)) fell(*b);
        b->loaded = false;
        if (b->dead) return;
        b->end_ms = now;
        // Not beaten: it may have been the last phase's actor, still there when this one's fight began.
        const auto alike = alike_.find({b->stage, b->variant});
        if (!b->fallen && alike != alike_.end() && !alike->second) alike_.erase(alike);
        if (!b->f.id) return;
        note("{} {} here: {}", tag(*b), b->fallen ? "was beaten" : "went away", books(*b));
    }

    // No cutscene goes on behind a loading screen; the server removes the bosses one by one.
    void on_world_loading() { cut_ = false; }

    // `by_us`: the server names our player as the source, true for what we inject too.
    void on_hp(uint32_t key, int64_t hp, int64_t max, bool by_us, uint64_t now) {
        Own* b = find(key);
        if (!b || max <= 0 || hp < 0) return;
        tidy(*b, now);
        const int64_t before = b->max > 0 ? b->hp : max;  // the first we hear of it: it was full
        b->hp = hp, b->max = max;
        if (b->dead && hp > 0) b->dead = b->fallen = false, b->f = {};  // it stood up again: another fight
        if (hp > before) {
            if (b->f.id && !at_floor(*b) && before <= floor_hp(*b)) {
                b->f.scene = b->fallen = false;  // its next phase
            }
            // Full again. A phase's own healing comes in a cutscene or amid the blows: that fight goes on.
            if (b->f.id && hp >= max - max / 100 && !cutscene(now) && (b->f.we_died || now - b->f.blow_ms >= kQuietMs)) {
                note("{} recovered here: this fight is over ({})", tag(*b), books(*b));
                b->f = {};
            }
            return;
        }
        if (hp == before) return;
        const int64_t lost = before - hp;
        if (lost == b->f.asked) return landed(*b, lost, now);
        if (!by_us) return;
        if (!b->dead) blow(*b, true, now);
        b->f.lost += lost, b->f.batch_ms = now;
        match(*b, now);
    }

    // The receipt of a blow of our player's.
    void on_receipt(uint32_t key, int64_t damage, uint64_t now) {
        if (damage > 0 && cut_ && now - cut_ms_ >= kCutStartMs) end_cutscene(now);  // we strike nobody in one
        if (damage > 0) blow_kept(key, now);
        Own* b = find(key);
        if (!b || damage <= 0 || (b->dead && !b->f.id)) return;
        tidy(*b, now);
        if (!b->dead) blow(*b, true, now);
        b->f.biggest = std::max(b->f.biggest, damage);
        b->f.receipts += damage, b->f.batch_ms = now;
        match(*b, now);
    }

    void on_struck_us(uint32_t key, uint64_t now) {
        blow_kept(key, now);
        if (Own* b = find(key); b && !b->dead) blow(*b, false, now);
    }

    void on_dead(uint32_t key, uint64_t now) {
        Own* b = find(key);
        if (!b || b->dead) return;
        fell(*b);
        b->dead = true;
        b->end_ms = now;
        if (b->f.id) note("{} fell here: {}", tag(*b), books(*b));
    }

    void on_own_death() {
        down_ = true;
        for (Own& b : mine_) b.f.we_died = true;
    }
    void on_own_up() { down_ = false; }

    void on_cutscene(uint64_t stage, bool start, uint64_t now) {
        if (start) {
            cut_ = true, cut_stage_ = stage, cut_ms_ = now;
            for (Own& b : mine_) {
                if (b.alive() && b.f.id && at_floor(b)) b.f.scene = true;
            }
            note("a cutscene of ours began");
        } else if (cut_ && stage == cut_stage_) {
            end_cutscene(now);
        }
    }
    // The stage went on to its next step. No sender of the end above was found in 4090.
    void on_stage_step(uint64_t stage, uint64_t now) {
        if (cut_ && stage == cut_stage_ && now - cut_ms_ >= kCutStartMs) end_cutscene(now);
    }
    // A sequence was deleted (its message as it came): if it names the cutscene's stage, that one is over too.
    void on_sequence_deleted(std::span<const uint8_t> message, uint64_t now) {
        uint8_t id[8];
        std::memcpy(id, &cut_stage_, 8);
        if (cut_ && cut_stage_ && std::search(message.begin(), message.end(), id, id + 8) != message.end()) {
            end_cutscene(now);
        }
    }

    // ---- what the other player's says
    void on_message(std::vector<Report> theirs, uint64_t now) {
        theirs_ = std::move(theirs);
        const bool back = !std::exchange(live_, true);
        look_alike();
        for (Own& b : mine_) {
            Fight& f = b.f;
            if (back) f.steady_ms = now;  // they have not heard yet what we did meanwhile
            if (!b.alive() || !f.id) continue;
            for (const Report& r : theirs_) {
                if (!same(b, r)) continue;
                if (f.seen.size() > 64) f.seen.clear();  // only a peer making up ids gets here: owed is capped anyway
                // A fight of theirs we hear of now, with ours under way: all they did in it counts, unless it is ending.
                const auto [seen, first] = f.seen.try_emplace(r.fight, r.over() || (r.flags & kDown) ? r.dealt : 0.0);
                if (!first && f.unheard) seen->second = r.dealt;  // before ours began, for all we know
                if (first && !r.over() && !f.join) f.join = r.fight, f.steady_ms = now;
                if (r.dealt > seen->second) {
                    f.owed = std::min(1.0, f.owed + (r.dealt - seen->second) / scale_);
                    seen->second = r.dealt;
                }
            }
            f.unheard = false;
        }
        for (const Report& r : theirs_) {
            if (!(r.flags & kFallen)) {  // it stood up again
                if (ended_.erase(r.fight)) std::erase_if(won_, [&](const Won& w) { return w.boss.fight == r.fight; });
                continue;
            }
            if (ended_.size() >= kMaxTracked) ended_.clear();
            if (!ended_.insert(r.fight).second) continue;
            const bool with_us = std::any_of(mine_.begin(), mine_.end(),
                                             [&](const Own& b) { return b.alive() && b.f.id && b.f.id == r.with; });
            // Not for one we beat before them, or it would fall by itself if we met it again. `with` alone: our
            // game was closed or crashed in between.
            const bool before = std::any_of(fell_.begin(), fell_.end(), [&](const Boss& b) { return same(b, r); });
            const bool ours_too = with_us || ((r.with || shared_.count(r.stage)) && !before);
            if (ours_too && won_.size() < kMaxTracked) won_.push_back({r, now});
        }
    }
    // The books stay: the fights go on from them if the link comes back.
    void on_link_lost() {
        live_ = false;
        sent_.clear();
    }

    // ---- every loop while sharing
    // `ready`: we are in the world, nothing is loading or paused.
    std::vector<Order> step(bool ready, uint64_t now) {
        if (cut_ && !cutscene(now)) {
            cut_ = false;
            note("no end of our cutscene came in {} s: taken as over", kCutsceneMs / 1000);
        }
        forget(now);
        std::vector<Order> orders;
        for (Own& b : mine_) {
            Fight& f = b.f;
            if (!b.alive() || !f.id) continue;
            if (cut_ && fighting(b, now)) f.blow_ms = now;  // a cutscene is no pause in the fight
            if (beaten(b, now)) {
                fell(b);
                continue;
            }
            tidy(b, now);
            if (live_) meet(b, now);
            if (f.asked && now - f.asked_ms >= kAskedMs) {
                if (f.cut += std::exchange(f.lost, 0); f.cut > 0) {  // its minimum HP cut it short
                    landed(b, std::min(f.cut, f.asked), now);
                    stuck(b);
                } else {
                    f.asked = 0;
                    if (++f.misses == 2) stuck(b);
                }
            }
            if (!ready || f.we_died || cut_ || f.asked || !fighting(b, now) || now - f.hit_ms < kHitGapMs) continue;
            if (now - f.finish_ms < kFinishGapMs) continue;  // both at once could take it to 0
            const bool finish = won(b);
            if (finish && !std::exchange(f.told_won, true)) {
                note("the other player's {} fell: ours is brought to its last bit and finished", tag(b));
            }
            const int64_t room = b.hp == f.stuck_hp ? 0 : b.hp - floor_hp(b);
            const double due = finish ? 1.0 : f.owed;
            // Its HP is told only when it changes: 1 HP to hear of it when our player has not hurt it yet.
            const int64_t hp = b.max <= 0 ? (due > 0 ? 1 : 0)
                                          : std::min({static_cast<int64_t>(std::llround(due * static_cast<double>(b.max))),
                                                      room, b.max / kHitParts, int64_t{INT32_MAX}}) /
                                                1000;
            if (hp >= 1) {
                f.asked = hp * 1000, f.cut = 0;
                f.asked_ms = f.hit_ms = now;
                f.tries = 0;
                orders.push_back({b.key, static_cast<int32_t>(hp)});
            } else if (finish) {
                if (f.tries == kFinishTries) {
                    forget_win(b);
                    note("{} would not fall: left at its last bit for our player ({:.1f}%)", tag(b), 100 * left(b));
                } else {
                    ++f.tries, f.finish_ms = f.hit_ms = now;
                    orders.push_back({b.key, 0});
                }
            }
        }
        return orders;
    }
    // It could not be sent (a menu, a cutscene): as if never asked.
    void order_refused(const Order& o) {
        Own* b = find(o.key);
        if (!b) return;
        if (o.hp) {
            b->f.asked = 0;
        } else if (b->f.tries > 0) {
            --b->f.tries, b->f.finish_ms = 0;
        }
    }

    std::optional<std::vector<uint8_t>> take_message(uint64_t now) {
        if (now - sent_ms_ < kReportMs) return std::nullopt;
        std::vector<Report> list;
        for (const bool alive : {true, false}) {
            for (const Own& b : mine_) {
                if (b.f.id && b.alive() == alive && list.size() < kMaxReports) list.push_back(report(b, now));
            }
        }
        auto bytes = encode(list);
        if (list.empty() ? sent_.size() <= 1 : bytes == sent_ && now - sent_ms_ < kRepeatMs) return std::nullopt;
        sent_ = bytes, sent_ms_ = now;
        return bytes;
    }

    // ---- questions
    bool cutscene(uint64_t now) const { return now < cutscene_until(); }
    // If nobody tells its end. 0: none.
    uint64_t cutscene_until() const { return cut_ ? cut_ms_ + kCutsceneMs : 0; }
    // This character is a boss our own game has: a copy of theirs would stand next to it.
    bool own_here(uint32_t variant, uint64_t now) const {
        if (std::any_of(kept_.begin(), kept_.end(), [&](const auto& k) { return k.second == variant; })) return true;
        // Theirs by its stage, when they tell of it: the same character may just be standing in our town,
        // and in our stage the boss may be another phase's.
        const auto theirs = std::find_if(theirs_.begin(), theirs_.end(),
                                         [&](const Report& r) { return live_ && !r.over() && r.variant == variant; });
        const bool told = theirs != theirs_.end();
        return std::any_of(mine_.begin(), mine_.end(), [&](const Own& b) {
            if (told && b.stage == theirs->stage && (b.alive() || (!b.fallen && now - b.end_ms < kBetweenMs))) return true;
            return b.alive() && b.variant == variant && (!told || fighting(b, now));
        });
    }
    // Until when we count as in a fight, if nothing more happens. Also for a moment after it: the stage is still
    // ending, or changing phase.
    uint64_t fight_until() const {
        uint64_t until = kept_until_;
        for (const Own& b : mine_) {
            if (b.f.id) until = std::max(until, b.alive() ? b.f.blow_ms + kFightMs : b.end_ms + kBetweenMs);
        }
        return until;
    }
    std::vector<Bar> bars(uint64_t now) const {
        std::vector<Bar> list;
        for (const Report& r : theirs_) {
            if (!live_ || r.over() || !(r.flags & (kFighting | kCutscene)) || own_here(r.variant, now)) continue;
            list.push_back({r.name, static_cast<float>(r.hp), (r.flags & kCutscene) != 0});
        }
        return list;
    }
    // What the log should say since the last time.
    std::vector<std::string> take_notes() { return std::exchange(notes_, {}); }

private:
    struct Fight {
        uint32_t id = 0;       // 0: no blow yet
        uint32_t with = 0;     // theirs, the same boss
        double dealt = 0;      // by our player
        double owed = 0;       // of theirs, still to come off ours
        double applied = 0;
        std::map<uint32_t, double> seen;  // their fights: how much of each is in our books
        bool unheard = false;  // it began while the link was lost, and no word since
        uint32_t join = 0;     // theirs that ours has to catch up with, once it proves to go on
        double late = 0;       // by this much
        uint64_t steady_ms = 0;
        int64_t lost = 0, receipts = 0;  // of our player's blows, not matched yet
        uint64_t batch_ms = 0;
        int64_t asked = 0;     // our injection under way
        int64_t cut = 0;       // lost to us without a receipt since then
        uint64_t asked_ms = 0, hit_ms = 0;
        int misses = 0;
        int64_t stuck_hp = -1;  // injections change nothing at this HP: wait until it moves by itself
        int64_t biggest = 0;    // our player's hardest blow
        uint64_t blow_ms = 0;
        bool we_died = false;   // since our last blow
        bool scene = false;     // a cutscene of ours began with it at its last bit
        int tries = 0;          // native hits to finish it, in this phase
        uint64_t finish_ms = 0, books_ms = 0;
        double books = 0, unpaid = 0;
        bool told = false, told_won = false, told_stuck = false, told_unpaid = false;
    };
    struct Own : Boss {
        uint32_t key = 0;
        std::string name;
        int64_t hp = 0, max = 0;  // max 0: not told yet
        bool loaded = true, dead = false, fallen = false;
        uint64_t end_ms = 0;
        Fight f;
        bool alive() const { return loaded && !dead; }
    };
    struct Waiting : Boss {
        std::string name;
    };
    struct Won {
        Report boss;  // theirs that fell
        uint64_t ms = 0;
    };

    static double share(int64_t hp, int64_t max) { return static_cast<double>(hp) / static_cast<double>(max); }
    static double left(const Own& b) { return b.max > 0 ? std::min(1.0, share(b.hp, b.max)) : 1.0; }
    // Wide enough that a native blow landing while our injection is under way cannot take it to 0
    // with it: that would leave the boss stunned instead of beaten.
    static int64_t floor_hp(const Own& b) {
        return std::max<int64_t>(1000, std::clamp(2 * b.f.biggest, b.max / 50, b.max / 10));
    }
    static bool at_floor(const Own& b) { return b.max > 0 && b.hp <= floor_hp(b); }
    static bool fighting(const Own& b, uint64_t now) {
        return b.alive() && b.f.id && now - b.f.blow_ms < kFightMs;
    }
    static std::string tag(const Own& b) { return std::format("\"{}\" (0x{:08X})", b.name, b.key); }
    static std::string books(const Own& b) {
        return std::format("{:.0f}% left, we dealt {:.0f}%, {:.0f}% came off for the other player's blows",
                           100 * left(b), 100 * b.f.dealt, 100 * b.f.applied);
    }
    template <class... Args>
    void note(std::format_string<Args...> fmt, Args&&... args) {
        notes_.push_back(std::format(fmt, std::forward<Args>(args)...));
    }

    Own* find(uint32_t key) {
        for (Own& b : mine_) {
            if (b.loaded && b.key == key) return &b;
        }
        return nullptr;
    }
    void forget(uint64_t now) {
        std::erase_if(mine_, [&](const Own& b) { return !b.alive() && (!b.f.id || now - b.end_ms >= kLingerMs); });
        std::erase_if(won_, [&](const Won& w) { return now - w.ms >= kWonMs; });
    }
    // Most quest bosses never die (pendiente-jefes.md 2.2): their stage takes over at their last bit with a
    // scene. A phase does too, but then the boss recovers or the blows go on.
    bool beaten(const Own& b, uint64_t now) const {
        return b.alive() && b.f.scene && at_floor(b) && !cutscene(now) && now - b.f.blow_ms >= kSettleMs;
    }
    void fell(Own& b) {
        forget_win(b);
        if (fell_.size() < kMaxTracked) fell_.insert(b);
        b.fallen = true;
    }
    bool won(const Own& b) const {
        return std::any_of(won_.begin(), won_.end(), [&](const Won& w) { return same(b, w.boss); });
    }
    void forget_win(const Own& b) {
        std::erase_if(won_, [&](const Won& w) { return same(b, w.boss); });
    }
    uint32_t next_id() {
        rng_ ^= rng_ << 13, rng_ ^= rng_ >> 17, rng_ ^= rng_ << 5;
        return rng_;
    }

    void blow_kept(uint32_t key, uint64_t now) {
        const auto k = kept_.find(key);
        if (k == kept_.end()) return;
        if (now >= kept_until_) {
            note("blows with our own 0x{:08X} (character {}): the host's quest steps wait", key, k->second);
        }
        kept_until_ = now + kFightMs;
    }

    void end_cutscene(uint64_t now) {
        cut_ = false;
        note("our cutscene ended after {} s", (now - cut_ms_) / 1000);
    }

    // The same boss in the other game. The id need not be the same there, so it only counts where several alike were
    // seen at once. If even that is the same for them (it is the stage's), none is shared: one blow would count twice.
    bool same(const Boss& b, const Report& r) const {
        if (r.stage != b.stage || r.variant != b.variant) return false;
        const auto alike = alike_.find({b.stage, b.variant});
        return alike == alike_.end() || (alike->second && r.sub == b.sub);
    }
    void look_alike() {
        const auto look = [&](const auto& list, auto there) {
            for (auto b = list.begin(); b != list.end(); ++b) {
                for (auto o = list.begin(); o != b; ++o) {
                    if (o->stage != b->stage || o->variant != b->variant || !there(*o, *b)) continue;
                    if (alike_.size() >= kMaxTracked) return;
                    bool& apart = alike_.try_emplace({b->stage, b->variant}, true).first->second;
                    if (o->sub != b->sub || !std::exchange(apart, false)) continue;
                    note("character {} is several times in stage 0x{:08X} and nothing tells them apart: the blows on them "
                         "are not shared", b->variant, b->stage);
                }
            }
        };
        look(theirs_, [](const Report& a, const Report& b) { return !a.over() && !b.over(); });
        look(mine_, [](const Own& a, const Own& b) { return a.alive() && b.alive() && (a.f.id || b.f.id); });
    }

    // A blow either way.
    void blow(Own& b, bool ours, uint64_t now) {
        if (!b.f.id) {
            b.f = {};
            b.f.id = next_id(), b.f.unheard = !live_;
            b.f.steady_ms = b.f.books_ms = now;
            look_alike();
            // What they did before is not for this fight; if theirs is still on, their HP is.
            for (const Report& r : theirs_) {
                b.f.seen[r.fight] = r.dealt;
                if (!b.f.join && !r.over() && same(b, r)) b.f.join = r.fight;
            }
            note("our fight with {} began", tag(b));
        }
        b.f.blow_ms = now;
        if (ours && !down_) b.f.we_died = false;  // down: an arrow or a burn of before
        if (!cut_) b.f.scene = b.fallen = false;
    }

    // HP lost to our player and receipts: what both agree on is native damage.
    void match(Own& b, uint64_t now) {
        Fight& f = b.f;
        const int64_t native = std::min(f.lost, f.receipts);
        if (native > 0) f.dealt += share(native, b.max), f.lost -= native, f.receipts -= native;
        if (f.asked && f.lost == f.asked) f.lost = 0, landed(b, f.asked, now);  // both in one message
    }

    // The batch is over. HP lost without a receipt is our injection if at most a tenth is missing (what the boss
    // healed since its HP was last told), or else nobody's to tell. It may still be the injection, cut short by the
    // boss's minimum HP, but not before the whole of it had its time to come (step).
    void tidy(Own& b, uint64_t now) {
        Fight& f = b.f;
        if (now - f.batch_ms < kBatchMs) return;
        if (f.lost > f.asked - f.asked / 10 && f.lost < f.asked) {
            landed(b, f.asked, now);
        } else if (f.lost > 0) {
            f.unpaid += share(f.lost, b.max), f.cut += f.lost;
        }
        f.lost = f.receipts = 0;
        if (f.with && f.dealt == 0 && f.unpaid > 0.05 && !f.told_unpaid) {
            f.told_unpaid = true;
            note("{} loses HP to us but the game sends no damage receipts for it: our blows cannot be shared", tag(b));
        }
    }

    void landed(Own& b, int64_t amount, uint64_t now) {
        Fight& f = b.f;
        f.owed = std::max(0.0, f.owed - share(amount, b.max));  // finishing takes more than they dealt
        f.applied += share(amount, b.max);
        f.asked = 0, f.misses = 0, f.hit_ms = now;
    }

    void stuck(Own& b) {
        b.f.stuck_hp = b.hp, b.f.misses = 0;
        if (std::exchange(b.f.told_stuck, true)) return;
        note("the other player's blows do not come off {} at {:.1f}% (its stage may keep it there, or the server does "
             "not take them): waiting until it moves", tag(b), 100 * left(b));
    }

    // Ours and theirs, as of their last message.
    void meet(Own& b, uint64_t now) {
        Fight& f = b.f;
        const auto r = std::find_if(theirs_.begin(), theirs_.end(), [&](const Report& x) { return !x.over() && same(b, x); });
        f.with = r != theirs_.end() ? r->fight : 0;
        if (f.with && !f.told) {
            f.told = true;
            if (shared_.size() < kMaxTracked) shared_.insert(b.stage);
            note("the other player is fighting {} too (theirs at {:.0f}%): what either of us takes off it counts on both",
                 tag(b), 100 * r->hp);
        }
        if (f.join && f.with != f.join) {
            f.join = 0, f.late = 0;  // that fight of theirs ended without us
        } else if (f.join && (r->flags & (kFighting | kCutscene | kDown)) != kFighting) {
            f.steady_ms = now, f.late = 0;
        } else if (f.join) {
            // Where ours would be had their fight counted from its start. The most we see: their HP is without the
            // blows of ours that they have not heard of yet.
            f.late = std::max(f.late, left(b) - f.owed - (1 - (1 - r->hp) / scale_));
            if (now - f.steady_ms >= kSteadyMs) {
                const double late = std::exchange(f.late, 0.0);
                f.join = 0, f.owed = std::min(1.0, f.owed + late);
                if (late >= 0.01) note("they were ahead of us on {}: ours goes down {:.0f}% to join them", tag(b), 100 * late);
            }
        }
        if (now - f.books_ms >= 15000 && f.books != f.dealt + f.applied) {
            f.books = f.dealt + f.applied, f.books_ms = now;
            note("{}: {}, {:.0f}% to go{}", tag(b), books(b), 100 * f.owed,
                 f.with ? std::format("; theirs at {:.0f}%", 100 * r->hp) : std::string());
        }
    }

    Report report(const Own& b, uint64_t now) const {
        Report r;
        r.stage = b.stage, r.variant = b.variant, r.sub = b.sub, r.fight = b.f.id, r.with = b.f.with;
        r.dealt = b.f.dealt;
        // With the blow not in `dealt` yet still on it: the two are read together (meet).
        r.hp = std::clamp(left(b) + (b.f.lost ? share(b.f.lost, b.max) : 0.0) - b.f.owed, 0.0, 1.0);
        r.name = b.name;
        if (b.alive() && !b.fallen) {
            r.flags = static_cast<uint8_t>((fighting(b, now) ? kFighting : 0) | (cutscene(now) ? kCutscene : 0) |
                                           (b.f.we_died ? kDown : 0));
        } else {
            r.flags = b.fallen ? kFallen : kGone;
        }
        return r;
    }

    std::vector<Own> mine_;
    std::map<uint32_t, uint32_t> kept_;  // key -> character (on_kept)
    std::map<uint32_t, Waiting> waiting_;  // key -> a found stage whose sequence has not started (on_found)
    std::set<uint32_t> sequences_;         // names of those that have
    uint64_t kept_until_ = 0;
    std::vector<Report> theirs_;  // their last message, kept when the link is lost (blow)
    std::vector<Won> won_;        // theirs fell, ours has not
    std::set<uint32_t> ended_;    // fights of theirs already looked at for that
    std::set<uint32_t> shared_;   // stages where we fought together
    std::set<std::pair<uint32_t, uint32_t>> met_;  // stage, variant: ours, for the log
    std::set<Boss> fell_;         // ours that fell
    std::map<std::pair<uint32_t, uint32_t>, bool> alike_;  // stage, variant: several at once; their ids differ
    double scale_ = 1;
    bool live_ = false;           // the link it came on is still up
    bool down_ = false;
    bool cut_ = false;
    uint64_t cut_stage_ = 0, cut_ms_ = 0;
    std::vector<uint8_t> sent_;   // empty: nothing on this link yet
    uint64_t sent_ms_ = 0;
    std::vector<std::string> notes_;
    uint32_t rng_;
};

}  // namespace cdmp::boss
