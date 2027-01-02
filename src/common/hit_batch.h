#pragma once
// Blows between the two players' worlds, the part that needs no game (guest_hits,
// player_hits and piece4_test use it): where the game's hit messages keep their
// fields, sending a real staggering batch again about another target, and the
// rules for the other player's blows on a boss, for finishing an enemy and for
// their enemies' blows on our own player.
// Pure logic, unit-tested (tests/hits_tests.inc).
//
// Layouts: the game's own parsers run on marked bytes, the same on 1.0.0.3549
// and 1.0.0.4090 (4014 lies between). [2976] in brackets, as the notes have it:
//   accessor (which attack): u8 type, then for
//     0, an action, 13 B [12]: u8 slot | u32 action hash | u16 id | u32 frame | u8
//     1, a projectile, 24 B: u32 owner | u32 index | u32 ProjectileInfo key | u8 | u32 a | u8 b | u32 shooter | u8
//     2: nothing. 3, 10 B: u8 | u32 | u16 | u16
//   DoFrameEventReq: u8 4 | u32 attacker | ... | +0x1FB accessor [0x1F7] | tag and data | target entries
//   AttackTargetAck: u32 target | u32 attacker | u8 flags | ... | +0x2D vec3 push (world direction) | ... |
//     +0x68 f32 angle the blow came from, seen from the target | ... | +0x71 target position [0x69] |
//     +0x7D vec3 (meaning unknown) | ... | +0x8B hit point, where the attack was [0x83] |
//     +0x97 vec3 where it came from | +0xA3 quat its rotation | ... |
//     +0xC3 the accessor of its DoFrameEventReq, to the end [0xBB]
//   ApplyActionRestrictionAck, 69 B [77]: u32 target | ... | +0x14 u64 delay | +0x1C u32 instance [0x24] | ... |
//     +0x2C u32 restriction [0x34] | +0x30 u32 attack hash [0x38] | +0x3C u8 slot type [0x44] | +0x41 u32 source [0x49]
//   ApplyBuffAck, 77 B: u32 holder | u32 buff | ... | +0x14 u32 instance | +0x18 u32 source | +0x1C u32 holder |
//     +0x29 vec3 source position | +0x39 and +0x41 u64 server ms | +0x49 u32 buff

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <iterator>
#include <map>
#include <numbers>
#include <optional>
#include <utility>
#include <vector>

#include "common/enemy_load.h"
#include "common/keys.h"
#include "common/protocol.h"

namespace cdmp::hit_batch {

using Bytes = std::vector<uint8_t>;

inline constexpr size_t kFrameAccessor = 0x1FB;
inline constexpr size_t kFrameHead = 0x20A;  // no target entry starts before
inline constexpr size_t kAtaTargetPos = 0x71, kAtaPoint = 0x8B, kAtaAccessor = 0xC3;
inline constexpr size_t kAtaPush = 0x2D, kAtaAngle = 0x68, kAtaHit2 = 0x7D, kAtaOrigin = 0x97, kAtaRot = 0xA3;
// The client turns the target to the yaw at kAtaYaw, before the reaction is chosen, when flags & kAtaTurns and
// the byte at kAtaYawSet (exe+0x573C40, 1.0.0.4090).
inline constexpr size_t kAtaFlags = 0x08, kAtaYaw = 0x28, kAtaYawSet = 0x2C;
inline constexpr uint8_t kAtaTurns = 0x10;
// The knock: its speed in m/s at kAtaKnock and, after it, a factor on how fast it slows down. With flags & 4 the
// client slides the target that far along the push (exe+0x1AA0370, 1.0.0.4090; docs/research/empuje-al-morir.md).
// And a second quat: with flags & 4 clear the client knocks along its -Z, not along the push.
inline constexpr size_t kAtaKnock = 0x41, kAtaRot2 = 0xB3;
inline constexpr size_t kAtaHash = 0x24;  // u32, which attack
// The finishing hits of the mod.
// The collision of a captured native kill (105149, t = 495.8); with our player
// as its owner it takes 7 HP and the death counts as a normal one (live test X2:
// motive 8, skill XP, loot; pieza4-botin-reaccion.md, pendiente-recompensas-progreso.md).
// Its hit (AttackTargetAck 8710E690, no restriction) makes the enemy die
// thrown away (18136804 -> 03A4E5C8 -> 4F69D6A0).
inline constexpr uint32_t kCollisionProjectile = 0xF2EE2678;
// The player's usual arrow: enemies die of it the common way (5B636249) in 26 of
// 32 kills, still a normal kill (muerte-realista.md, 448 deaths). As a finisher it
// did not kill in any logged kill on 4090, so it only delayed the death. [coop] finish_arrow.
inline constexpr uint32_t kArrowProjectile = 0xF653A168;
// GuestHit byte 12, beside the accessor type (0..3): the sender's blows with that attack stagger.
inline constexpr uint8_t kGuestStaggers = 0x80;
// GuestHit (proto::EventKind): u32 copy | u32 action hash | u32 frame | u8 accessor type, kGuestStaggers |
// i32 the sender's base for that attack | i32 the base of the sender's basic attack (HP x1000, 0 = none).
inline constexpr size_t kGuestHitSize = 21, kGuestHitBase = 13, kGuestHitBasic = 17;
// Stagger is all or nothing per attack (pieza4-capturas.md §2.3: P(AAR) is ~binary).
inline bool mostly_staggers(uint32_t blows, uint32_t staggers) { return blows >= 2 && staggers * 10 >= blows * 8; }
inline constexpr size_t kAarSize = 69, kAarDelay = 0x14, kAarInstance = 0x1C, kAarRestriction = 0x2C,
                        kAarSlotType = 0x3C, kAarSource = 0x41;
inline constexpr size_t kBuffSize = 77, kBuffId = 0x04, kBuffInstance = 0x14, kBuffSource = 0x18, kBuffHolder = 0x1C,
                        kBuffSourcePos = 0x29, kBuffServerMs = 0x39, kBuffServerMs2 = 0x41, kBuffId2 = 0x49;

inline uint32_t u32_at(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
template <typename T>
void put(Bytes& b, size_t at, const T& v) {
    std::memcpy(b.data() + at, &v, sizeof v);
}

// The hit buffs (CC_Push...) and restrictions of the game's staggers: no others are taken from the other player
// or from a file.
inline constexpr uint32_t kHitBuffs[] = {7, 1104, 1105, 1106, 1107, 1109, 1112, 1120, 10159, 12031, 15033, 60008};
inline constexpr uint32_t kHitRestrictions[] = {0x79156D1B, 0x67AE8750, 0xF931B81A, 0xFFCFA077,
                                                0x58B15AA0, 0xE55D252F, 0x5A6EBE95, 0x38121DC3};

// ---- which attack
constexpr uint64_t act_key(uint32_t hash, uint32_t frame) { return static_cast<uint64_t>(hash) << 32 | frame; }

inline size_t accessor_size(uint8_t type) {
    constexpr size_t kSize[] = {13, 24, 1, 10};
    return type < std::size(kSize) ? kSize[type] : 0;
}

// Action hash + frame. A projectile: its ProjectileInfo key and a << 8 | b, which decide
// its attack and damage (pendiente-proyectiles.md §1.3).
inline uint64_t act_of(const uint8_t* accessor) {
    if (accessor[0] == 0) return act_key(u32_at(accessor + 2), u32_at(accessor + 8));
    if (accessor[0] == 1) return act_key(u32_at(accessor + 9), u32_at(accessor + 14) << 8 | accessor[18]);
    return act_key(0, accessor[0]);  // names no attack: one key for all of its type
}

// The head of a whole DoFrameEventReq (p[0] == 4): which attack it is. nullopt: split, or not laid
// out as we know it. One that names no target is far shorter than those we pass on.
struct FrameHead {
    uint64_t act;
    uint8_t type;
    uint16_t tag;
};
inline std::optional<FrameHead> frame_head(const uint8_t* p, size_t n) {
    if (n <= kFrameAccessor || p[0] != 4) return std::nullopt;
    const uint8_t* a = p + kFrameAccessor;
    const size_t end = kFrameAccessor + accessor_size(a[0]);
    if (end == kFrameAccessor || n < end + 2) return std::nullopt;
    FrameHead f{act_of(a), a[0], 0};
    std::memcpy(&f.tag, p + end, 2);
    return f;
}

// A message with neither attack data (tag 0) nor a target is a frame event of the action, not a blow: the guest
// sends them standing with a sword drawn (action sword_wait) and falling (wait_fall_default).
inline bool may_be_blow(uint16_t tag, size_t targets) { return tag == 0 || targets != 0; }

// The first 4 bytes anywhere in a message that `is` accepts (a key, at any offset); 0 = none.
template <class Is>
uint32_t find_u32(const uint8_t* p, size_t n, Is is) {
    for (size_t at = 0; at + 4 <= n; ++at) {
        if (const uint32_t v = u32_at(p + at); is(v)) return v;
    }
    return 0;
}

// ---- what an attack costs. Votes: base HP x10 -> clean blows that gave it; the most voted one wins (crits are x2).
inline int mode_of(const std::map<int, int>& votes) {
    int best = 0, n = 0;
    for (const auto& [v, c] : votes) {
        if (c > n) best = v, n = c;
    }
    return best;
}

// The base (HP x10) of the basic attack of whoever learnt `attacks`: the one most of them have; 0 = none.
// shortcut: a tie goes to the higher one (the odd bases seen are the weak 1-6 HP); weigh by how often each
// attack is used if a player's basic attack is ever read wrong.
template <class Attacks>
int basic_base_x10(const Attacks& attacks) {
    std::map<int, int> with;  // base -> attacks that have it
    for (const auto& [act, a] : attacks) {
        if (const int base = mode_of(a.base_votes); base > 0) ++with[base];
    }
    int basic = 0, most = 0;
    for (const auto& [base, n] : with) {
        if (n >= most) basic = base, most = n;
    }
    return basic;
}

// The base (HP) a blow of the other player takes, and where it is from. `theirs` and `their_basic` came
// off the network (x1000): taken only above 0, and cut at `max_hp`.
struct GuestBase {
    double hp;
    const char* source;
};
inline GuestBase guest_base(int32_t theirs, double ours, double measured, int32_t their_basic, double max_hp,
                            double last_resort) {
    if (theirs > 0) return {std::min(theirs / 1000.0, max_hp), "theirs"};
    if (ours > 0) return {ours, "ours"};
    if (measured > 0) return {measured, "measured"};
    if (their_basic > 0) return {std::min(their_basic / 1000.0, max_hp), "their basic attack"};
    return {last_resort, "default"};
}

// ---- a physical hit: a body or a thing that runs into an actor (thrown or knocked into it)
// The client reports it with AttackByCollisionReq, not with a DoFrameEventReq: u32 victim | u32 attacker (0 = none) |
// u32 0 | vec3 point | vec3 dir | u32 ProjectileInfo | u32 0 (exe+0xC21730, 1.0.0.4090). Our server has no copy, so
// one on a copy does nothing there; [coop] guest_hit_collision passes ours on as a blow.
inline constexpr size_t kCollisionReqSize = 44, kCollisionReqAttacker = 4, kCollisionReqProjectile = 36;
inline constexpr double kCollisionHp = 7.0;  // what kCollisionProjectile takes with a player as its owner (X2)
inline constexpr uint64_t kCollisionGapMs = 1000;
// The frame of such a GuestHit: one no attack has, so the owner never takes a reaction learnt for its ProjectileInfo.
// Under (kCollisionProjectile, 0) it keeps our finishing hit's, which throws a dying enemy: not for a living one.
inline constexpr uint32_t kCollisionFrame = 0xFFFFFFFF;

// The GuestHit for such a report; empty = our player is not its attacker, or it has no ProjectileInfo (the game's
// server does nothing for key 0). The caller checked that the victim is a copy. `learnt` = our base (HP) for that
// ProjectileInfo, 0 = none.
// shortcut: a ProjectileInfo never learnt counts as 7 HP, measured only for kCollisionProjectile; a heavy thrown
// thing may be worth more.
inline Bytes collision_guest_hit(const uint8_t* p, size_t n, uint32_t own, double learnt) {
    if (n != kCollisionReqSize || !own || u32_at(p + kCollisionReqAttacker) != own ||
        !u32_at(p + kCollisionReqProjectile)) {
        return {};
    }
    Bytes ev(kGuestHitSize);
    std::memcpy(ev.data(), p, 4);
    std::memcpy(ev.data() + 4, p + kCollisionReqProjectile, 4);
    put(ev, 8, kCollisionFrame);
    ev[12] = 1;  // like a projectile: a thrown thing lands far from us
    const auto base = static_cast<int32_t>(std::lround((learnt > 0 ? learnt : kCollisionHp) * 1000));
    std::memcpy(ev.data() + kGuestHitBase, &base, 4);
    return ev;
}

// One a second for each copy.
// shortcut: a capture has one enemy reported 7 times on copies within a second (pieza4-capturas.md §1.2); a real
// second hit inside that second is lost.
inline bool collision_due(uint64_t& last_ms, uint64_t now_ms) {
    if (last_ms && now_ms - last_ms < kCollisionGapMs) return false;
    last_ms = now_ms;
    return true;
}

// ---- the server's messages about a blow
// Laid out as we know it: its accessor fills exactly the rest of the message.
inline bool is_attack_target(const uint8_t* p, size_t n) {
    return n > kAtaAccessor && n == kAtaAccessor + accessor_size(p[kAtaAccessor]);
}

// Who gave the blow of a restriction; 0 = it is not laid out as we know it.
inline uint32_t restriction_source(const uint8_t* p, size_t n) {
    const uint32_t source = n == kAarSize ? u32_at(p + kAarSource) : 0;
    return net::keys::is_actor_key(source) ? source : 0;
}

// The hit buff (CC_Push...) of that same blow. The game ties the two by their instance: all 610
// captured restrictions of enemies came with one (pieza4-tambaleo.md §4.1), and without it there is
// no stagger (live test R1). 1021 and 1023 are the damage.
inline bool pairs(const Bytes& aar, const uint8_t* buff, size_t n) {
    if (aar.size() != kAarSize || n != kBuffSize) return false;
    const uint32_t instance = u32_at(aar.data() + kAarInstance), id = u32_at(buff + kBuffId);
    return instance && instance == u32_at(buff + kBuffInstance) && u32_at(aar.data()) == u32_at(buff) &&
           u32_at(aar.data() + kAarSource) == u32_at(buff + kBuffSource) && id != 1021 && id != 1023;
}

// The same stagger for another target, from another source. Both must have their size.
inline void retarget(Bytes& aar, Bytes& buff, uint32_t target, uint32_t source, uint32_t instance,
                     const std::optional<proto::Vec3>& source_pos, uint64_t server_ms) {
    put(aar, 0, target);
    put(aar, kAarInstance, instance);
    put(aar, kAarSource, source);
    put(buff, 0, target);
    put(buff, kBuffInstance, instance);
    put(buff, kBuffSource, source);
    put(buff, kBuffHolder, target);
    if (source_pos) {
        const float xyz[3] = {source_pos->x, source_pos->y, source_pos->z};
        put(buff, kBuffSourcePos, xyz);
    }
    if (server_ms) {
        put(buff, kBuffServerMs, server_ms);
        put(buff, kBuffServerMs2, server_ms);
    }
}

// A layout checked on the game's real messages. After a patch moved the fields nothing
// matches: said once, instead of blows that silently stop working (3840 to 4014).
struct LayoutCheck {
    static constexpr uint32_t kWrong = 5;
    uint32_t wrong = 0;
    bool right = false;
    // True when it is time to say so: the first right one, or the last of kWrong with none right.
    bool saw(bool ok) {
        if (right) return false;
        if (ok) return right = true;
        return ++wrong == kWrong;
    }
};

// ---- PlayerHit (proto::EventKind): u32 attacker copy | u32 action hash | i64 damage x1000 (0 =
// unknown) | f32 how far from its attacker it caught the copy of the receiver, m (0 = no melee blow,
// or unknown). Then, optionally, how the sender's own player reacts to that attack: u8 flags |
// u16 size | AttackTargetAck | [restriction | hit buff, when it staggers].
inline constexpr size_t kPlayerHitReach = 16;
inline constexpr size_t kPlayerHitHead = 20;
inline constexpr uint8_t kHasTemplates = 1, kStaggers = 2;
struct Reaction {
    Bytes ata, aar, buff;  // no aar and buff: it does not stagger
};

inline void put_reaction(Bytes& ev, const Reaction& r) {
    ev.push_back(static_cast<uint8_t>(kHasTemplates | (r.aar.empty() ? 0 : kStaggers)));
    ev.push_back(static_cast<uint8_t>(r.ata.size()));
    ev.push_back(static_cast<uint8_t>(r.ata.size() >> 8));
    for (const Bytes* b : {&r.ata, &r.aar, &r.buff}) ev.insert(ev.end(), b->begin(), b->end());
}

inline bool finite_vec3(const Bytes& b, size_t at) {
    float f[3];
    std::memcpy(f, b.data() + at, sizeof f);
    return std::isfinite(f[0]) && std::isfinite(f[1]) && std::isfinite(f[2]);
}

// nullopt: none, or not the messages of our build (another version of the mod, garbage).
inline std::optional<Reaction> read_reaction(const Bytes& ev) {
    constexpr size_t kAt = kPlayerHitHead + 3;
    if (ev.size() < kAt || !(ev[kPlayerHitHead] & kHasTemplates)) return std::nullopt;
    const size_t n = ev[kPlayerHitHead + 1] | static_cast<size_t>(ev[kPlayerHitHead + 2]) << 8;
    const bool staggers = (ev[kPlayerHitHead] & kStaggers) != 0;
    if (ev.size() != kAt + n + (staggers ? kAarSize + kBuffSize : 0)) return std::nullopt;
    const auto ata = ev.begin() + kAt, aar = ata + static_cast<ptrdiff_t>(n);
    Reaction r{Bytes(ata, aar), {}, {}};
    if (!is_attack_target(r.ata.data(), n) || !finite_vec3(r.ata, kAtaTargetPos) || !finite_vec3(r.ata, kAtaPoint)) {
        return std::nullopt;
    }
    if (staggers) {
        r.aar.assign(aar, aar + kAarSize);
        r.buff.assign(aar + kAarSize, ev.end());
    }
    return r;
}

// ---- the hit buffs on an enemy ([coop] relay_knocks)
// Those that stagger, knock down or pull: CC_PushLight, -Normal, -Hard, CC_KnockDown, 1109, 1112, CC_Pull and three
// skills' (DamagedActionRestrictionBuffData, pieza4-tambaleo.md §2.2). Buff 7, of another level, is left out.
inline bool is_knock_buff(const uint8_t* p, size_t n) {
    constexpr uint32_t kKnockBuffs[] = {1104, 1105, 1106, 1107, 1109, 1112, 1120, 10159, 12031, 15033};
    return n == kBuffSize && std::find(std::begin(kKnockBuffs), std::end(kKnockBuffs), u32_at(p + kBuffId)) !=
                                 std::end(kKnockBuffs);
}

// Every captured hit buff had 0x27 at +0x20, by all signs 2976's "none": the value moves with a patch. The buff
// constructor of 1.0.0.4090 (exe+0x2529640) sets 0x2C there (3549: 0x2B), and some processors run only on that one.
inline constexpr size_t kBuffMark = 0x20;
inline constexpr uint8_t kNoBuffMark = 0x2C;

// One of those from the network for our copy `copy` of their enemy: about that copy alone and laid out as every
// captured one (§4.1). Who gave it (kBuffSource) is the caller's to scrub. +0x20 is not taken from the network: the
// game gets its own "none".
// 1.0.0.4090, read: the handler (exe+0xDF8270) skips a holder that is not there or has no buff component, and
// exe+0xBC02B0 a buff it has no data for.
inline bool clean_knock_buff(Bytes& m, uint32_t copy) {
    const uint8_t* p = m.data();
    if (!is_knock_buff(p, m.size()) || u32_at(p) != copy || u32_at(p + kBuffHolder) != copy ||
        u32_at(p + kBuffId2) != u32_at(p + kBuffId) || !u32_at(p + kBuffInstance)) {
        return false;
    }
    constexpr uint8_t kNoTag[8] = {};  // +0x21: no tagged actor
    if (u32_at(p + 0x08) != 0 || u32_at(p + 0x0C) != 1 /* level */ || u32_at(p + 0x10) > 1 ||
        std::memcmp(p + 0x21, kNoTag, sizeof kNoTag) != 0 || p[0x35] > 15 || p[0x36] > 15 /* blow levels */ ||
        p[0x37] > 1 || p[0x38] != 1 || !finite_vec3(m, kBuffSourcePos)) {
        return false;
    }
    m[kBuffMark] = kNoBuffMark;
    return true;
}

// ---- which way a blow goes
// The heading of a rotation as the game computes it (of its +Z axis).
inline float yaw_of(const proto::Quat& q) {
    return std::atan2(2 * (q.x * q.z + q.y * q.w), 1 - 2 * (q.x * q.x + q.y * q.y));
}

inline proto::Vec3 vec3_at(const Bytes& b, size_t at) {
    proto::Vec3 v;
    std::memcpy(&v, b.data() + at, sizeof v);
    return v;
}

// A learnt AttackTargetAck moved to the enemy at `at`: its points are from another place.
inline void place_hit(Bytes& ata, const proto::Vec3& at) {
    if (!is_attack_target(ata.data(), ata.size()) || !finite_vec3(ata, kAtaTargetPos) || !std::isfinite(at.x) ||
        !std::isfinite(at.y) || !std::isfinite(at.z)) {
        return;
    }
    const proto::Vec3 old = vec3_at(ata, kAtaTargetPos), now{at.x, at.y + 1, at.z};
    put(ata, kAtaTargetPos, now);
    // Moved only if it is a point by the old one: it may be a direction.
    proto::Vec3 p = vec3_at(ata, kAtaHit2);
    if (std::hypot(p.x - old.x, p.y - old.y, p.z - old.z) < 5.f) {  // NaN and infinity fail too
        p.x += now.x - old.x, p.y += now.y - old.y, p.z += now.z - old.z;
        put(ata, kAtaHit2, p);
    }
}

// Turns an AttackTargetAck into one of a blow from `from` on an enemy at `at`: push, angle,
// rotation and the attacker's side, the latter relative to the message's own target position.
// `turns`: the message's yaw is another blow's and turns with this one; else it stays as it came. False: nothing
// written.
// shortcut: the second quat (kAtaRot2) stays as learnt; whose rotation it is has not been checked. The guest's
// "hit on copy" line prints its yaw.
inline bool aim(Bytes& ata, const proto::Vec3& from, const proto::Vec3& at,
                const std::optional<proto::Quat>& target_rot, bool turns = true) {
    const float dx = at.x - from.x, dz = at.z - from.z, len = std::hypot(dx, dz);
    if (!is_attack_target(ata.data(), ata.size()) || !(len > 0.05f && len < 100.f) || !std::isfinite(at.y - from.y) ||
        !finite_vec3(ata, kAtaTargetPos)) {
        return false;
    }
    constexpr float kTurn = 2 * std::numbers::pi_v<float>;
    proto::Vec3 push = vec3_at(ata, kAtaPush);
    const float h = std::hypot(push.x, push.z);
    std::optional<float> facing;
    if (target_rot) facing = yaw_of(*target_rot);
    // An attack that turns its target turns it with the blow: left as learnt, the enemy faces where THAT blow came
    // from and is knocked from there.
    // shortcut: the yaw is taken to follow the blow (AttackInfo+0x7A = 1: the server's atan2 of its direction). One
    // that turns by a fixed offset from the old facing may come out turned; the guest's "hit on copy" line shows it.
    if (turns && (ata[kAtaFlags] & kAtaTurns) && ata[kAtaYawSet]) {
        float yaw;
        std::memcpy(&yaw, ata.data() + kAtaYaw, sizeof yaw);
        yaw = h > 0.01f && h < 1000.f && std::isfinite(yaw)
                  ? std::remainder(yaw + std::atan2(dx, dz) - std::atan2(push.x, push.z), kTurn)
                  : std::atan2(dx, dz);
        put(ata, kAtaYaw, yaw);
        facing = yaw;
    }
    // shortcut: an attack that pulls will push; read the template's sign if one shows up.
    if (h < 1000.f) {  // NaN and infinity fail too
        push.x = dx / len * h, push.z = dz / len * h;
        put(ata, kAtaPush, push);
    }
    if (facing) put(ata, kAtaAngle, std::remainder(std::atan2(dx, dz) - *facing, kTurn));
    // The game's forward is -Z.
    const float half = std::atan2(-dx, -dz) / 2;
    put(ata, kAtaRot, proto::Quat{0, std::sin(half), 0, std::cos(half)});
    const proto::Vec3 hit = vec3_at(ata, kAtaTargetPos);
    const proto::Vec3 attacker{hit.x - dx, hit.y + (from.y - at.y), hit.z - dz};
    put(ata, kAtaPoint, attacker);
    put(ata, kAtaOrigin, attacker);
    return true;
}

// ---- what of our own blows lasts into another session (CrimsonTogether_learnt.txt)
// Both templates are built up from zeros: only the listed bytes are the old blow's, so no actor, instance, place,
// direction or time of its session can go back into the game. place_hit, aim and retarget then write the new
// blow's target, places and directions. Fields: 1.0.0.4090, the ack's constructor exe+0xD7E0680 and its writer
// exe+0x2CC5EE0. Idempotent: a line of the file is checked with the same function.
inline void copy_field(const uint8_t* from, Bytes& to, size_t at, size_t n) { std::memcpy(to.data() + at, from + at, n); }

// The AttackTargetAck of a clean blow of an action (a projectile's names its owner, index and shooter); else
// nullopt. Kept: the three result words' low bytes, the attack's hash, constants and accessor, the knock's
// strength and size, and the target position, only for place_hit to move the points by it.
// shortcut: no knock window (the constructor's "none"), and nothing of the result words above their low byte; put
// them back if a stored blow is seen to push or react less than one learnt in the session.
inline std::optional<Bytes> portable_ata(const uint8_t* p, size_t n) {
    if (!is_attack_target(p, n) || p[kAtaAccessor] != 0 || p[kAtaFlags] != 0xF7) return std::nullopt;
    const Bytes old(p, p + n);
    const auto finite = [&](size_t at) {
        float f;
        std::memcpy(&f, p + at, sizeof f);
        return std::isfinite(f);
    };
    const proto::Vec3 push = vec3_at(old, kAtaPush);
    const float h = std::hypot(push.x, push.z);
    float yaw = 0;
    // The yaw as far as it is from the push's heading, which is all aim() takes of the two: the push now points +Z.
    if (old[kAtaYawSet] && h > 0.01f) {
        std::memcpy(&yaw, p + kAtaYaw, sizeof yaw);
        yaw = std::remainder(yaw - std::atan2(push.x, push.z), 2 * std::numbers::pi_v<float>);
    }
    if (!finite_vec3(old, kAtaTargetPos) || !std::isfinite(push.y) || !(h < 1000.f) || !std::isfinite(yaw) ||
        !finite(kAtaKnock) || !finite(kAtaKnock + 4)) {
        return std::nullopt;
    }
    Bytes b(n, 0);
    b[kAtaFlags] = 0xF7;
    copy_field(p, b, 0x10, 1), copy_field(p, b, 0x20, 1);  // the reaction's class, its second flags
    b[0x1E] = b[0x1F] = 0xFF;                  // as constructed
    copy_field(p, b, 0x24, 4);                       // attack hash
    put(b, kAtaYaw, yaw);
    copy_field(p, b, kAtaYawSet, 1);
    put(b, kAtaPush, proto::Vec3{0, push.y, h});
    // When it was struck: long past, but not 0, or the client skips the knock (exe+0x8B84670).
    put(b, 0x39, uint64_t{1});
    copy_field(p, b, kAtaKnock, 8);
    put(b, 0x61, -1.0f);                       // no knock window
    copy_field(p, b, 0x65, 2), copy_field(p, b, 0x6C, 1);  // the attack's constants
    put(b, 0x6D, int32_t{-1});                 // as constructed
    copy_field(p, b, kAtaTargetPos, 12);
    const proto::Vec3 pos = vec3_at(old, kAtaTargetPos), other = vec3_at(old, kAtaHit2);
    if (std::hypot(other.x - pos.x, other.y - pos.y, other.z - pos.z) < 5.f) copy_field(p, b, kAtaHit2, 12);  // as place_hit
    copy_field(p, b, 0x89, 2);
    put(b, kAtaRot, proto::Quat{});
    put(b, kAtaRot2, proto::Quat{});           // the writer never sets it
    copy_field(p, b, kAtaAccessor, 6);               // type, slot, action hash; not the action's id
    copy_field(p, b, kAtaAccessor + 8, 4);           // frame
    return b;
}

// The restriction and hit buff of a stagger of ours, the same way. Kept: restriction, attack hash, blow levels,
// buff and its level. False (both left as they are): not a stagger we know.
inline bool portable_stagger(Bytes& aar, Bytes& buff) {
    if (aar.size() != kAarSize || buff.size() != kBuffSize) return false;
    const uint32_t restriction = u32_at(aar.data() + kAarRestriction), id = u32_at(buff.data() + kBuffId);
    if (std::find(std::begin(kHitRestrictions), std::end(kHitRestrictions), restriction) ==
            std::end(kHitRestrictions) ||
        std::find(std::begin(kHitBuffs), std::end(kHitBuffs), id) == std::end(kHitBuffs)) {
        return false;
    }
    Bytes a(kAarSize, 0), b(kBuffSize, 0);
    put(a, 0x04, proto::Quat{});  // the client reads neither this nor the angle after the instance
    copy_field(aar.data(), a, kAarRestriction, 8);
    copy_field(aar.data(), a, 0x3D, 4);  // levels, flag, "play the reaction"
    put(b, kBuffId, id), put(b, kBuffId2, id);
    copy_field(buff.data(), b, 0x0C, 1), copy_field(buff.data(), b, 0x10, 1), copy_field(buff.data(), b, 0x20, 1);
    copy_field(buff.data(), b, 0x35, 4);  // levels
    put(b, kBuffServerMs, uint64_t{1}), put(b, kBuffServerMs2, uint64_t{1});
    aar = std::move(a), buff = std::move(b);
    return true;
}

// The target of an AttackTargetAck that answers a finishing hit of `own`, our player; else 0.
inline uint32_t finisher_target(const uint8_t* p, size_t n, uint32_t own) {
    if (!own || !is_attack_target(p, n) || p[kAtaAccessor] != 1) return 0;
    const uint32_t projectile = u32_at(p + kAtaAccessor + 9);
    if (projectile != kCollisionProjectile && projectile != kArrowProjectile) return 0;
    return u32_at(p + 4) == own ? u32_at(p) : 0;
}

// AttackByCollisionReq's vec3 after the point, for our finisher on `at` by an attacker at `from`. For the collision
// it is the way back to the attacker: the server pushes the other way (15 of 15 finishers, 0.6.2 and 0.6.3: sent
// towards the enemy, its push came out towards the attacker and the corpse flew there). The arrow's is its flight.
// shortcut: the turned-round vector has not been tried in game, and the arrow's was never measured (finish_arrow, off).
inline proto::Vec3 finisher_dir(const proto::Vec3& from, const proto::Vec3& at, bool arrow) {
    const float dx = at.x - from.x, dz = at.z - from.z, len = std::sqrt(dx * dx + dz * dz) + 1e-4f;
    const float sign = arrow ? 1.f : -1.f;
    return {sign * dx / len, 0.f, sign * dz / len};
}

// [coop] finish_push: an answer we show for their blow may be another attack's, with its knock: our collision's has
// 11 m/s on a kill, a borrowed one had 9 m/s, where a sword's is 1 (docs/research/empuje-al-morir.md). It gets the
// knock of `blow` instead, our game's answer to their attack, or a sword's when we have none; never a faster one than
// it has. true: changed.
// shortcut: the push only. The death animation follows the attack's hash and levels (muerte-realista.md §1.1), which
// stay: finish_swing is the trial for that.
inline bool soften_knock(Bytes& ata, const Bytes& blow) {
    float is[2], want[2] = {1.f, 1.f};  // speed, factor
    if (ata.size() < kAtaKnock + sizeof is) return false;
    std::memcpy(is, ata.data() + kAtaKnock, sizeof is);
    if (blow.size() >= kAtaKnock + sizeof want) {
        float b[2];
        std::memcpy(b, blow.data() + kAtaKnock, sizeof b);
        // It may come from CrimsonTogether_learnt.txt, which may hold anything; with no factor the slide would never stop.
        if (b[0] >= 0 && b[0] <= 30 && b[1] >= 0.5f && b[1] <= 4) std::memcpy(want, b, sizeof want);
    }
    if (!(is[0] > want[0])) return false;
    std::memcpy(ata.data() + kAtaKnock, want, sizeof want);
    return true;
}

// [coop] finish_swing, a trial against the thrown death: our collision's own AttackTargetAck is another attack than a
// swing (and knocks with 11.00 where our sword has 1.00), so one of our real blows takes its place (B2 in
// muerte-realista.md). shortcut: never seen in game; whether our client picks the death from this message, or from
// the collision object it simulates, is not known.
// A template for it: a clean swing (an action, F7) that pushes; the one that knocks least, the newest on a tie.
inline bool better_swing(const Bytes& ata, const Bytes& kept) {
    if (!is_attack_target(ata.data(), ata.size()) || ata[kAtaAccessor] != 0 || ata[kAtaFlags] != 0xF7) return false;
    const auto push = vec3_at(ata, kAtaPush);
    if (!(std::hypot(push.x, push.z) > 0.01f)) return false;
    if (kept.empty()) return true;
    float knock = 0, had = 0;
    std::memcpy(&knock, ata.data() + kAtaKnock, 4);
    std::memcpy(&had, kept.data() + kAtaKnock, 4);
    return knock <= had;
}

// That template as a blow on `enemy` at `at`, by `attacker` from `from`. nullopt: none, or it cannot be turned there.
inline std::optional<Bytes> swing_at(Bytes swing, uint32_t enemy, uint32_t attacker, const proto::Vec3& from,
                                     const proto::Vec3& at, const std::optional<proto::Quat>& target_rot) {
    if (swing.empty()) return std::nullopt;
    put(swing, 0, enemy);
    put(swing, 4, attacker);
    place_hit(swing, at);
    if (!aim(swing, from, at, target_rot)) return std::nullopt;
    return swing;
}

// ---- a blow waits for the playout delay of the copy that gives it, so it lands when its swing does on screen.
struct DelayedBlows {
    static constexpr uint64_t kLateMs = 1000;  // the co-op loop stood still meanwhile (a loading screen): too late to land
    static constexpr size_t kMax = 128;
    std::deque<std::pair<uint64_t, proto::GameEvent>> waiting;  // due when, the blow

    void add(uint64_t due, const proto::GameEvent& ev) {
        if (waiting.size() < kMax) waiting.emplace_back(due, ev);
    }
    std::vector<proto::GameEvent> take(uint64_t now) {
        std::vector<proto::GameEvent> out;
        for (; !waiting.empty() && waiting.front().first <= now; waiting.pop_front()) {
            if (now - waiting.front().first < kLateMs) out.push_back(std::move(waiting.front().second));
        }
        return out;
    }
};

// By the time a melee blow lands on our screen we are clearly out of its reach: it caught our copy at
// `caught_m`, and arms and weapon reach some 4 m from an enemy's middle even when it stood closer.
// Garbage in `caught_m` (the other side's) never makes a blow miss by itself.
inline bool dodged(float caught_m, float now_m) {
    return caught_m > 0 && now_m > std::max(caught_m, 2.0f) + 2.0f;
}

// A request of ours waits for the game's next message, at most 3 s (troc_sniffer.cpp), and is
// answered just after: until then the HP we last saw may not count it.
inline constexpr uint64_t kLandsMs = 3500;

// ---- the other player's blows on a boss of ours (pendiente-jefes.md §2.5-2.6, §3 A.3): the stage
// our game plays decides how the fight goes on and ends, so they only take HP, never the last of it.
inline const char* boss_refusal(bool shared, bool cutscene, int64_t hp, bool invulnerable) {
    if (!shared) return "it is a boss, and quests and bosses are not shared";
    if (cutscene) return "it is a boss, and our game plays a cutscene";
    if (hp < 0) return "it is a boss whose HP is not known yet (our own player has to hit it first)";
    if (invulnerable) return "it is a boss that takes no damage now (our own last blows did none)";
    return nullptr;
}

struct Boss {
    static constexpr uint64_t kDryMs = 3000;

    uint32_t dry = 0;       // our own player's blows in a row that took nothing off it...
    uint64_t blow_ms = 0;   // ...the last one
    int64_t strongest = 0;  // the most HP (x1000) one of ours took
    std::deque<std::pair<uint64_t, int64_t>> sent;  // the other player's: when, HP x1000
    uint64_t finish_ms = 0;  // when our finishing blow was last asked for

    void our_blow(uint64_t now) { ++dry, blow_ms = now; }
    void our_damage(int64_t hp) {
        if (hp <= 0) return;
        dry = 0;
        strongest = std::max(strongest, hp);
    }
    // The request the other player's blow goes in by skips the game's own check for this. Two in a
    // row: one alone is often a parry (1 blow in 5 of the captures did nothing).
    bool invulnerable(uint64_t now) const { return dry >= 2 && now - blow_ms < kDryMs; }

    // Our finishing blow takes all that is left: with one of theirs still on its way both would add up to the last
    // HP. It waits for those, and theirs take nothing from now on, or its turn would never come while they strike.
    bool may_finish(uint64_t now) {
        finish_ms = now;
        std::erase_if(sent, [&](const auto& s) { return now - s.first >= kLandsMs; });
        return sent.empty();
    }

    // The whole HP one of their blows may take off it at `hp` (x1000). At 0 by that request it would be
    // left stunned outside its stage, and the quest could hang: what may land at the same moment is
    // left too, their blows still on their way and one of our own player's (a critical is x2).
    int32_t take(int32_t damage, int64_t hp, uint64_t now) {
        if (finish_ms && now - finish_ms < kLandsMs) return 0;
        std::erase_if(sent, [&](const auto& s) { return now - s.first >= kLandsMs; });
        int64_t spare = hp - 1000 - 2 * strongest;
        for (const auto& s : sent) spare -= s.second;
        const auto taken = static_cast<int32_t>(std::clamp<int64_t>(spare / 1000, 0, std::max(damage, 0)));
        if (taken) sent.emplace_back(now, taken * int64_t{1000});
        return taken;
    }
};

// ---- finishing a normal enemy left at 1 HP: a hit of our own player's, a second one if it is
// still alive, and only then the cheat kill, which gives no XP.
enum class Finish { Wait, Hit, Cheat };
inline constexpr uint32_t kFinishHits = 2;
inline constexpr uint64_t kFinishTryMs = 300;  // for each: a death comes ~10 ms after its blow (127 captured)
inline Finish next_finish(uint32_t hits_sent, uint64_t since_ms) {
    if (since_ms < kFinishTryMs) return Finish::Wait;
    return hits_sent < kFinishHits ? Finish::Hit : Finish::Cheat;
}
// Down to 1 HP is asked for once while it may still be on its way: twice adds up to 0, which leaves
// the enemy stunned instead of dead. The hit after it may be repeated.
struct DownToOne {
    std::map<uint32_t, uint64_t> sent;  // enemy -> when

    bool on_its_way(uint32_t enemy, uint64_t now) {
        std::erase_if(sent, [&](const auto& s) { return now - s.second >= kLandsMs; });
        return sent.contains(enemy);
    }
};
// That last resort kills for good, whatever the game thinks: only an enemy still fighting us, or one
// left stunned at 0 HP, and never one that a quest's stage placed, or may have: a death the stage did
// not expect could hang the quest. Those stay at 1 HP for the next real blow. A quest places them by
// sequences and by schedules (cd_seq_quest_crowman_boss_4000_dlc and ..._4000_schedule_dlc).
inline bool may_cheat(const enemy_load::Origin& origin, bool stunned, bool fighting_us) {
    using enemy_load::OriginKind;
    if (origin.kind == OriginKind::Sequence || origin.kind == OriginKind::Unknown) return false;
    if (origin.kind == OriginKind::Schedule && enemy_load::origin_class(origin.id) != 1) return false;
    return stunned || fighting_us;
}

// ---- the other player's enemies' blows on our own player. The request they go in by never kills: the one that
// takes our last HP leaves us at 0, alive. So each is judged on what those still on their way leave.
struct OurHp {
    static constexpr uint64_t kWindowMs = 1000;       // the blows of this long together take at most half our max HP
    static constexpr uint64_t kLethalAfterMs = 5000;  // one kills only this soon after another, never alone

    int64_t hp = -1, max = 0;  // x1000, as our server last told them; -1 and 0: not known
    bool from_game = false;    // they are our game's own figures instead: see seen()
    uint64_t zero_ms = 0;      // when it fell to 0
    bool died = false;         // the game said so
    std::deque<std::pair<uint64_t, int64_t>> sent;    // asked for and not answered yet: when, HP x1000
    std::deque<std::pair<uint64_t, int64_t>> recent;  // their blows of the last second: when, HP x1000
    uint64_t last_ms = 0;                             // the last of them

    // `by_nobody`: no enemy did it, as in the answer to a request of ours. A fall may pass for one:
    // then the next blow counts too little, and `corpse` is the net for that.
    void told(int64_t now_hp, int64_t now_max, bool by_nobody, uint64_t now) {
        from_game = false;
        if (by_nobody && now_hp < hp && !sent.empty()) sent.pop_front();
        if (now_hp == 0 && hp != 0) zero_ms = now;
        if (now_hp > 0) died = false;
        hp = now_hp;
        if (now_max > 0) max = now_max;
    }
    // Our server says our HP only when it changes: at full HP since we came in it has said nothing. Until it does,
    // the game's own figure stands in, and no blow judged on it kills. Called all the time with what the game has.
    void seen(int64_t game_hp, int64_t game_max, uint64_t now) {
        if (hp >= 0 && (!from_game || left(now) != hp)) return;  // the server's word, or a blow is on its way
        from_game = game_hp > 0 && game_hp <= game_max;          // else dead, or its stats were not read
        hp = from_game ? game_hp : -1;
        if (from_game) max = game_max;
    }
    // A load: the figure from before says nothing about the save's (kept, it could count a full player as nearly
    // dead), and after a death nothing tells us that we are alive again; a respawn does, right after.
    void loading() { hp = -1, max = 0, died = false; }
    // Dead, or it is about to be said. At 0 HP and no death, whatever took us there, blows still count: they end it.
    bool corpse(uint64_t now) const { return hp == 0 && (died || now - zero_ms < kFinishTryMs); }

    int64_t left(uint64_t now) {
        std::erase_if(sent, [&](const auto& s) { return now - s.first >= kLandsMs; });
        int64_t rest = hp;
        for (const auto& s : sent) rest -= s.second;
        return rest;
    }
    // What a request may take of `loss`: never the last HP.
    int64_t cut(int64_t loss, uint64_t now) {
        return std::clamp<int64_t>(loss, 0, std::max<int64_t>(left(now) - 1000, 0));
    }

    struct Blow {
        int64_t damage = 0;   // to ask for, x1000
        bool lethal = false;  // and then the blow that kills
    };
    Blow take(int64_t damage, bool may_kill, uint64_t now) {
        if (hp < 0) return {};  // a game load forgot our HP: nothing is judged until it is known again
        std::erase_if(recent, [&](const auto& r) { return now - r.first >= kWindowMs; });
        int64_t room = max / 2;
        for (const auto& r : recent) room -= r.second;
        damage = std::min(damage, room);
        const Blow blow{cut(damage, now),
                        may_kill && !from_game && damage >= left(now) && last_ms && now - last_ms < kLethalAfterMs};
        last_ms = now;  // also when it took nothing: at 1 HP the next one must kill
        if (blow.damage) recent.emplace_back(now, blow.damage);
        return blow;
    }
};

}  // namespace cdmp::hit_batch
