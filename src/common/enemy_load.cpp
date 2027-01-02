#include "common/enemy_load.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

#include "common/enemy_tables_2976.h"
#include "common/keys.h"

namespace cdmp::enemy_load {
namespace {

using net::keys::is_class;

uint32_t u32_at(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

bool is_key_shape(uint32_t v) { return is_class(v, net::keys::kClassWorld) || is_class(v, net::keys::kClassPlayer); }

template <size_t N>
bool sorted_has(const uint32_t (&table)[N], uint32_t v) {
    return std::binary_search(std::begin(table), std::end(table), v);
}

// T0 = the Transform's position: f32 pos[3], quat[4], scale[3] = 1,1,1.
bool transform_at(std::span<const uint8_t> load, size_t at) {
    if (at + 40 > load.size()) return false;
    float f[10];
    std::memcpy(f, load.data() + at, sizeof f);
    for (float v : f) {
        if (!std::isfinite(v)) return false;
    }
    const float n2 = f[3] * f[3] + f[4] * f[4] + f[5] * f[5] + f[6] * f[6];
    return n2 >= 0.81f && n2 <= 1.21f && f[7] == 1.0f && f[8] == 1.0f && f[9] == 1.0f;
}

// The signature 0C 00 | 8 x 00 | FF x 4 (unique in 5,332 of 5,332 captured
// loads), a few u32, then T0. Build 2976: T0 at signature + 18. Build 3840 put
// one more u32 there (tester's 11-28 dump: "920010B0" then the Transform):
// + 22, and the 2976 origin offsets read the scale ("schedule 0x00013F80" = the
// bytes 80 3F 01 00) and every enemy was "origin not allowed". Build 4090 has
// one more again (its AI component's load reader exe+0x2382B90 calls 0x18369B0
// before the Transform, 3549's exe+0x222A8B0 does not): + 26 (seen in a load
// of the second evening), and every enemy was "no T0". The Transform's shape
// decides which; none = no T0 (a wrong T0 is worse than none: the sender zeroes
// the schedule fields it finds there).
struct T0 {
    size_t at = 0;
    bool b4090 = false;
};
std::optional<T0> find_t0(std::span<const uint8_t> load) {
    static const uint8_t kSig[14] = {0x0C, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF};
    for (size_t i = 0x24; i + sizeof kSig + 18 + 40 <= load.size(); ++i) {
        if (std::memcmp(load.data() + i, kSig, sizeof kSig) != 0) continue;
        // The farthest first: read too early, an unrotated one's w passes for its scale.
        for (size_t extra : {size_t{8}, size_t{4}, size_t{0}}) {
            if (transform_at(load, i + 18 + extra)) return T0{i + 18 + extra, extra == 8};
        }
        return std::nullopt;  // the signature is unique: no other place to look
    }
    return std::nullopt;
}

// Build 4090, from the same reader: T0+40 to +53 as before | +67 u32 n and n x 4 B | +111 u8: 1 = a block of 229
// bytes follows, with u32 n and n x 4 B at +196, u32 n and n x 217 B at +324 | u32 faction node (looked up in
// FactionNodeSpawnInfo) | u32 (the slot, going by 2976's order) | ... at least 252 bytes more of the AI block.
// The offsets are those with empty lists; each list moves what follows it.
OriginAt fields_4090(std::span<const uint8_t> load, size_t t0) {
    OriginAt at{t0, 0, 0};
    size_t moved = t0;
    // False when the list cannot be one: what follows it is not looked for.
    const auto list = [&](size_t off, size_t each) {
        if (moved + off + 4 > load.size()) return false;
        const uint32_t n = u32_at(load.data() + moved + off);
        if (n > load.size() / each) return false;
        moved += n * each;
        return true;
    };
    if (!list(67, 4) || moved + 112 > load.size()) return at;
    const bool block = load[moved + 111] != 0;
    if (block && (!list(196, 4) || !list(324, 217))) return at;
    const size_t node = moved + (block ? 341 : 112);
    if (node + 8 > load.size()) return at;
    at.node = node;
    // The stage: its component comes after others whose readers are protected, so its place is not known and it
    // is looked for: a name's hash, then an ambient stage's id 0x2000xxxx. In 2976 it was some 400 bytes after
    // the AI block; twice that is searched, up to the component of the last Transform (51 bytes of it come first),
    // whose coordinates can look like an id. Something else taken for one only keeps that enemy from being shared.
    const size_t from = node + 260;
    const auto last = last_transform(load);
    const size_t end = std::min(from + 800, last && last->at > 51 ? last->at - 51 : load.size());
    for (size_t i = from; i + 12 <= end; ++i) {
        const uint32_t hash = u32_at(load.data() + i);
        if (u32_at(load.data() + i + 4) >> 16 != 0x2000 || hash < 0x10000 || hash == 0xFFFFFFFF) continue;
        at.stage = i;
        break;
    }
    return at;
}

}  // namespace

std::optional<Head> read_head(std::span<const uint8_t> load) {
    if (load.size() < 0x40) return std::nullopt;
    uint16_t len;
    std::memcpy(&len, load.data(), 2);
    if (static_cast<size_t>(len) + 2 != load.size()) return std::nullopt;
    Head h;
    h.type = load[2];
    h.key = u32_at(load.data() + 3);
    h.owner = u32_at(load.data() + 7);
    h.variant = u32_at(load.data() + 0x18);
    h.faction = u32_at(load.data() + 0x1C);
    return h;
}

std::string name(std::span<const uint8_t> load) {
    std::string s;
    if (load.size() <= 0x24) return s;
    const uint32_t chars = u32_at(load.data() + 0x20);
    for (uint32_t i = 0; i < chars && i < 40 && 0x24 + 2 * static_cast<size_t>(i) + 1 < load.size(); ++i) {
        const char c = static_cast<char>(load[0x24 + 2 * static_cast<size_t>(i)]);
        s.push_back(c >= 0x20 && c < 0x7F ? c : '?');
    }
    return s;
}

std::optional<Transform> last_transform(std::span<const uint8_t> load) {
    static const uint8_t kMarker[20] = {0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x80, 0x3F, 0x00, 0x00,
                                        0x80, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (load.size() < sizeof kMarker + 29) return std::nullopt;
    for (size_t i = load.size() - sizeof kMarker; i > 28; --i) {
        if (std::memcmp(load.data() + i, kMarker, sizeof kMarker) != 0) continue;
        float f[7];
        std::memcpy(f, load.data() + i - 28, sizeof f);
        for (float v : f) {
            if (!std::isfinite(v)) return std::nullopt;
        }
        return Transform{i - 28, {f[0], f[1], f[2]}, {f[3], f[4], f[5], f[6]}};
    }
    return std::nullopt;
}

std::optional<Tail> parse_tail(std::span<const uint8_t> pl) {
    // 1.0.0.3840 loads end 3 bytes later than 2976's (the character load's
    // Transform moved from 154 to 157 bytes before the end, tester's log
    // 27 Nov): a few bytes after the children list are skipped, fewest first.
    for (size_t pad = 0; pad <= kMaxTailPad; ++pad) {
        if (pl.size() < pad + 10) break;
        if (auto t = parse_tail_at(pl.first(pl.size() - pad))) {
            t->pad = pad;
            return t;
        }
    }
    return std::nullopt;
}

std::optional<Tail> parse_tail_at(std::span<const uint8_t> pl) {
    const size_t len = pl.size();
    for (size_t n = 0; n <= 64; ++n) {
        if (len < 2 + 4 * n + 8) break;
        const size_t o = len - 2 - 4 * n;
        if (o < 8) break;
        uint16_t cnt;
        std::memcpy(&cnt, pl.data() + o, 2);
        if (cnt != n) continue;
        bool keys = true;
        for (size_t i = 0; i < n; ++i) keys = keys && is_key_shape(u32_at(pl.data() + o + 2 + 4 * i));
        if (!keys) continue;
        const size_t ac = o - 4;
        for (size_t m = 0; m <= 32; ++m) {
            if (ac < 4 * m + 2 + 8) break;
            const size_t ho = ac - 4 * m - 2;
            uint16_t hm;
            std::memcpy(&hm, pl.data() + ho, 2);
            if (hm != m) continue;
            bool hk = true;
            for (size_t i = 0; i < m; ++i) hk = hk && is_key_shape(u32_at(pl.data() + ho + 2 + 4 * i));
            if (!hk) continue;
            // The parent is none or a key: bytes a newer build appends must
            // not pass for one (a zero tail read one pad too short).
            if (const uint32_t parent = u32_at(pl.data() + ac); parent != 0 && !is_key_shape(parent)) continue;
            Tail t;
            t.ac = ac;
            t.parent = u32_at(pl.data() + ac);
            for (size_t i = 0; i < n; ++i) t.children.push_back(u32_at(pl.data() + o + 2 + 4 * i));
            for (size_t i = 0; i < m; ++i) t.hierarchy.push_back(u32_at(pl.data() + ho + 2 + 4 * i));
            return t;
        }
    }
    return std::nullopt;
}

bool cut_ties(std::vector<uint8_t>& load, const std::set<uint32_t>& gone) {
    const auto tail = parse_tail(load);
    if (!tail) return false;
    std::vector<uint32_t> end = {gone.count(tail->parent) ? 0 : tail->parent};
    for (uint32_t c : tail->children) {
        if (!gone.count(c)) end.push_back(c);
    }
    const auto n = static_cast<uint16_t>(end.size() - 1);
    if (end[0] == tail->parent && n == tail->children.size()) return false;
    const std::vector<uint8_t> pad(load.end() - static_cast<ptrdiff_t>(tail->pad), load.end());
    load.resize(tail->ac + 6 + 4 * size_t{n});
    std::memcpy(load.data() + tail->ac, &end[0], 4);
    std::memcpy(load.data() + tail->ac + 4, &n, 2);
    if (n) std::memcpy(load.data() + tail->ac + 6, end.data() + 1, 4 * size_t{n});
    load.insert(load.end(), pad.begin(), pad.end());
    const auto len = static_cast<uint16_t>(load.size() - 2);
    std::memcpy(load.data(), &len, 2);
    return true;
}

// ClientPartyActorComponent (4090: reader exe+0x2517270), found by the actor's
// own key in its member list: u64 number (0x201_xxxxxxxx) | u32 leader | u32 |
// 12 B | u8 | u32 n | n keys | 3 x {u32 formation | u32 own index | u32 m |
// m keys | u32 leader}. 2976 had one of the last part, with a u8 in it.
std::optional<PartyBlock> find_party(std::span<const uint8_t> pl, uint32_t own) {
    const size_t len = pl.size();
    for (size_t pos = 33; pos + 4 <= len; ++pos) {
        if (u32_at(pl.data() + pos) != own) continue;
        for (size_t idx = 0; idx < 64 && pos >= 4 * idx + 33; ++idx) {
            const size_t keys_at = pos - 4 * idx, start = keys_at - 33;
            const uint32_t n = u32_at(pl.data() + keys_at - 4);
            if (!(idx < n && n <= 100)) continue;
            uint64_t number;
            std::memcpy(&number, pl.data() + start, 8);
            if ((number >> 32) != 0x201 || !is_key_shape(u32_at(pl.data() + start + 8)) || pl[start + 28] > 1) continue;
            PartyBlock b{start, keys_at + 4 * size_t{n}, number, n, 0};
            bool ours = false, ok = true;
            for (int part = 0; part < 3 && ok; ++part) {
                ok = b.end + 16 <= len;
                if (!ok) break;
                ours = ours || u32_at(pl.data() + b.end + 4) == idx;
                const uint32_t m = u32_at(pl.data() + b.end + 8);
                b.followers += m;
                b.end += 16 + 4 * size_t{m};
                ok = m <= 100 && b.end <= len;
            }
            if (ok && ours) return b;
        }
    }
    return std::nullopt;
}

const std::vector<uint8_t>& solo_party() {
    static const std::vector<uint8_t> solo = [] {
        std::vector<uint8_t> b(81, 0);
        b[28] = 0x01;                                                                 // u8 Party+0x24
        for (size_t part = 33; part < 81; part += 16) std::memset(b.data() + part + 4, 0xFF, 4);  // own index -1
        return b;
    }();
    return solo;
}

// The first list of the Skill component (4090: reader exe+0x21AD390): 03 04 FF FF FF FF | u32 n | n x {u32 key,
// 4 x u32} | 4 x u32 | u32 | u32 | u16 FFFF. In 2976 an entry was the key alone: with only that gone, the game could
// not unpack any of 9 copies (31 Dec).
int strip_docked(std::vector<uint8_t>& load, std::vector<uint32_t>* removed) {
    static const uint8_t kHead[6] = {0x03, 0x04, 0xFF, 0xFF, 0xFF, 0xFF};
    constexpr size_t kEntry = 20, kToMark = 24;
    for (size_t i = 5; i + 14 <= load.size(); ++i) {
        if (std::memcmp(load.data() + i, kHead, sizeof kHead) != 0) continue;
        const uint32_t n = u32_at(load.data() + i + 6);
        const size_t first = i + 10;
        if (n < 1 || n > 8 || !net::keys::is_game_world_key(u32_at(load.data() + first))) continue;
        const size_t end = first + n * kEntry;
        if (end + kToMark + 2 > load.size() || load[end + kToMark] != 0xFF || load[end + kToMark + 1] != 0xFF) return -1;
        for (size_t at = first; at < end; at += kEntry) {
            if (!net::keys::is_game_world_key(u32_at(load.data() + at))) return -1;
        }
        for (size_t at = first; removed && at < end; at += kEntry) removed->push_back(u32_at(load.data() + at));
        std::memset(load.data() + i + 6, 0, 4);
        load.erase(load.begin() + static_cast<ptrdiff_t>(first), load.begin() + static_cast<ptrdiff_t>(end));
        return static_cast<int>(n);
    }
    return 0;
}

std::optional<OriginAt> origin_at(std::span<const uint8_t> load) {
    const auto t0 = find_t0(load);
    if (!t0) return std::nullopt;
    return t0->b4090 ? fields_4090(load, t0->at) : OriginAt{t0->at, t0->at + 390, t0->at + 1043};
}

uint32_t stage_number(std::span<const uint8_t> load) {
    const auto at = origin_at(load);
    if (!at || at->t0 + 54 > load.size() || !u32_at(load.data() + at->t0 + 42)) return 0;
    const uint32_t stage = u32_at(load.data() + at->t0 + 50);
    return (stage & 0xF0000000u) == 0x20000000u && (stage & 0x0FFFFFFFu) ? stage : 0;
}

uint32_t restore_schedule(std::vector<uint8_t>& load, uint64_t identity, uint32_t stage) {
    if (identity_kind(identity) != OriginKind::Schedule || !(stage & 0x1FFFFFFF)) return 0;
    const auto at = origin_at(load);
    if (!at || at->t0 + 54 > load.size()) return 0;
    const auto hash = static_cast<uint32_t>((identity & 0x00FFFFFFFFFFFFFFu) >> 24);
    const auto element = static_cast<uint32_t>(identity & 0xFFFFFFu);
    static const uint8_t kCut[10] = {};  // the hash, the element and the low half of the stage number
    if (!hash || std::memcmp(load.data() + at->t0 + 42, kCut, sizeof kCut) != 0) return 0;
    uint16_t high;
    std::memcpy(&high, load.data() + at->t0 + 52, sizeof high);
    if ((high & 0xF000) != 0x2000) return 0;
    // The stage's component names it again, some 1,000 bytes on: the hash (cut there too), the element and the whole
    // number (6 of 6 dumped loads, one place each).
    size_t again = 0;
    for (size_t i = at->t0 + 200; i + 12 <= load.size(); ++i) {
        const uint32_t n = u32_at(load.data() + i + 8);
        if (u32_at(load.data() + i) || u32_at(load.data() + i + 4) != element || (n >> 16) != high || !(n & 0xFFFF)) {
            continue;
        }
        if (again) return 0;  // two places look like it
        again = i;
    }
    if (!again) return 0;
    const uint32_t theirs = u32_at(load.data() + again + 8);
    for (const size_t off : {at->t0 + 42, again}) {
        std::memcpy(load.data() + off, &hash, 4);
        std::memcpy(load.data() + off + 4, &element, 4);
        std::memcpy(load.data() + off + 8, &stage, 4);
    }
    return theirs;
}

std::optional<size_t> t0_offset(std::span<const uint8_t> load) {
    const auto t0 = find_t0(load);
    return t0 && !t0->b4090 ? std::optional(t0->at) : std::nullopt;
}

Origin origin(std::span<const uint8_t> load) {
    const auto o = origin_at(load);
    if (!o) return {};
    auto at = [&](size_t off) { return off + 4 <= load.size() ? u32_at(load.data() + off) : 0u; };
    if (const uint32_t schedule = at(o->t0 + 42)) return {OriginKind::Schedule, schedule, at(o->t0 + 46)};
    if (const uint32_t seq = o->stage ? at(o->stage) : 0; seq && (at(o->stage + 4) & 0xF0000000u) == 0x20000000u) {
        return {OriginKind::Sequence, seq, at(o->stage + 4) & 0xFFFFu};
    }
    if (const uint32_t node = o->node ? at(o->node) : 0;
        node && node != 0xFFFFFFFF && o->node + 6 <= load.size()) {
        uint16_t slot;
        std::memcpy(&slot, load.data() + o->node + 4, 2);
        return {OriginKind::FactionNode, node, slot};
    }
    return {OriginKind::None, 0, 0};
}

float flat_distance(const proto::Vec3& a, const proto::Vec3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.z - b.z) * (a.z - b.z));
}

bool is_table_hostile_faction(uint32_t faction) { return sorted_has(tables_2976::kHostileFactions, faction); }
bool is_excluded_variant(uint32_t variant) { return sorted_has(tables_2976::kExcludedVariants, variant); }
bool may_learn_faction(uint32_t faction) { return faction > std::end(tables_2976::kHostileFactions)[-1]; }
int origin_class(uint32_t hash) {
    if (sorted_has(tables_2976::kAllowedOrigins, hash)) return 1;
    if (sorted_has(tables_2976::kCautionOrigins, hash)) return 2;
    return 0;
}

bool from_quest_stage(std::span<const uint8_t> load) {
    const Origin o = origin(load);
    return (o.kind == OriginKind::Sequence || o.kind == OriginKind::Schedule) && origin_class(o.id) != 1;
}

bool is_enemy(const Head& head, bool at_us) { return at_us || is_table_hostile_faction(head.faction); }
bool fights_us(uint32_t faction, bool engaged, bool aimed) {
    return engaged || (aimed && is_table_hostile_faction(faction));
}

bool may_be_copied(const Head& head, bool shared) {
    return is_excluded_variant(head.variant) ? shared && (head.type == 3 || head.type == 4) : head.type == 3;
}

Check zone_check(std::span<const uint8_t> load, const ZoneRules& rules) {
    const auto h = read_head(load);
    if (!h) return {Verdict::No, 0, "not one record"};
    if (h->type != 3) return {Verdict::No, 0, "not a person"};
    if (h->owner != 0) return {Verdict::No, 0, "it has an owner"};
    if (!net::keys::is_game_world_key(h->key)) return {Verdict::No, 0, "not a world key of the game"};
    const auto tail = parse_tail(load);
    if (!tail) return {Verdict::No, 0, "its tail could not be read"};
    if (!tail->hierarchy.empty()) return {Verdict::No, 0, "it has hierarchy children"};
    const bool learnt = std::find(rules.learnt_factions.begin(), rules.learnt_factions.end(), h->faction) !=
                        rules.learnt_factions.end();
    if (h->faction == 0 || (!is_table_hostile_faction(h->faction) && !learnt)) {
        return {Verdict::No, 0, "not a hostile faction"};
    }
    if (is_excluded_variant(h->variant)) return {Verdict::No, 0, "a boss or unique variant"};
    const Origin o = origin(load);
    switch (o.kind) {
        case OriginKind::Unknown: return {Verdict::No, 0, "no T0"};
        case OriginKind::Schedule:
        case OriginKind::Sequence: {
            const int c = origin_class(o.id);
            if (c == 0) return {Verdict::No, 0, "origin not allowed"};
            if (c == 2 && !rules.caution) return {Verdict::No, 0, "node or faction event"};
            break;
        }
        case OriginKind::FactionNode:
        case OriginKind::None: break;
    }
    if (tail->parent) return {Verdict::FollowParent, tail->parent, "a camp member"};
    return {Verdict::Yes, 0, ""};
}

uint64_t spawn_identity(std::span<const uint8_t> load) {
    const Origin o = origin(load);
    uint64_t where = (static_cast<uint64_t>(o.id) << 24) ^ o.sub;
    if (o.kind == OriginKind::None || o.kind == OriginKind::Unknown) {
        const auto h = read_head(load);
        const auto t = last_transform(load);
        const auto cell = [](float v) {
            return static_cast<uint64_t>(static_cast<int64_t>(std::floor(std::clamp(v, -1e6f, 1e6f) / 10.0f)));
        };
        where = ((h ? h->variant : 0) * uint64_t{0x9E3779B97F4A7C15}) ^
                (t ? (cell(t->pos.x) << 20) ^ (cell(t->pos.z) & 0xFFFFF) : 0);
    }
    return (static_cast<uint64_t>(static_cast<uint8_t>(o.kind)) << 56) | (where & 0x00FFFFFFFFFFFFFFu);
}

}  // namespace cdmp::enemy_load
