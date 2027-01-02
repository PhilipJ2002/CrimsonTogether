}  // namespace

// The module itself (loot_twin.cpp) with a pretend game around it: a clock, the two queues and our hidden enemy.
#include <windows.h>

#include <functional>
#include <map>
#include <optional>

#include "mod/game/actor_lookup.h"
#include "mod/log.h"
#include "mod/net/native_suppress.h"

namespace loot_game {
uint64_t clock = 1000000;
uint64_t ms() { return clock; }
bool posts = true;  // false: the game stands in a menu, what is queued never goes out
std::function<void(uint16_t op)> on_request;
struct Packet {
    uint16_t op;
    std::vector<uint8_t> payload;
};
std::vector<Packet> asked, shown;  // to our server; to our client
std::map<uint32_t, proto::Vec3> actors;
std::optional<net::HiddenTwin> hidden;
}  // namespace loot_game

#define GetTickCount64 loot_game::ms
#include "mod/net/loot_twin.cpp"
#undef GetTickCount64

namespace cdmp {
void log::write(Level, std::string_view) {}
std::optional<uintptr_t> game::find_actor(uint32_t) { return std::nullopt; }
std::optional<proto::Vec3> game::actor_world_position(uint32_t key) {
    const auto a = loot_game::actors.find(key);
    return a == loot_game::actors.end() ? std::nullopt : std::optional(a->second);
}
namespace net {
uint32_t capture_own_player_key() { return 0xA0100001; }
std::optional<HiddenTwin> suppress_twin_of(uint32_t) { return loot_game::hidden; }
bool sniffer_world_loading() { return false; }
bool sniffer_inject_c2s(std::vector<uint8_t> p) {
    const uint16_t op = loot::get<uint16_t>(p, 0);
    loot_game::asked.push_back({op, {p.begin() + 5, p.end()}});
    if (loot_game::posts) loot_observe_c2s(p.data(), p.size());
    if (loot_game::on_request) loot_game::on_request(op);
    return true;
}
void puppet_inject_s2c(uint16_t op, const std::vector<uint8_t>& payload, uint64_t) {
    loot_game::shown.push_back({op, payload});
}
}  // namespace net
}  // namespace cdmp

namespace {

// A blow of ours: `targets` of 720 B each behind an action's event (or a projectile), with the 141 B of attack data.
loot::Bytes loot_test_blow(uint32_t own, const std::vector<uint32_t>& targets, bool action = true) {
    loot::Bytes b(loot::kAccessor + (action ? 13 : 24) + 2 + 141 + targets.size() * loot::kEntry);
    for (size_t i = 0; i < b.size(); ++i) b[i] = static_cast<uint8_t>(i * 7);
    b[0] = 4;
    loot::put(b, 1, own);
    b[loot::kAccessor] = action ? 0 : 1;
    const size_t tail = loot::kAccessor + (action ? 13 : 24);
    loot::put(b, tail, uint16_t{0});
    for (size_t i = 0; i < targets.size(); ++i) {
        const size_t e = tail + 2 + 141 + i * loot::kEntry;
        loot::put(b, e, targets[i]);
        std::memset(b.data() + e + move_parent::kParent, 0xFF, 8);
    }
    return b;
}

void test_loot_worth() {
    loot::Death d;
    d.here = d.hit = d.loot_on = d.twins_work = true;
    d.distance = 10;
    auto w = loot::worth(d);
    CHECK(w.loot && w.credit && !w.native);
    // Our own enemy is there too: it takes the credit, the twin only gives the loot.
    d.native = true;
    w = loot::worth(d);
    CHECK(w.loot && !w.credit && w.native);
    // A quest's own enemy is left alone while quests are not shared, and pays nothing twice.
    d.from_stage = d.placed = true;
    w = loot::worth(d);
    CHECK(!w.loot && !w.credit && !w.native);  // it lives on, with its own loot
    // Shared: whoever killed it, wherever, whatever guest_loot says.
    d.shared = true;
    d.hit = d.loot_on = false;
    d.distance = 140;
    w = loot::worth(d);
    CHECK(!w.loot && !w.credit && w.native);
    // Not knowing where it stands, a blow would move it: the quest could not find it again.
    d.placed = false, d.hit = d.loot_on = true, d.distance = 10;
    w = loot::worth(d);
    CHECK(!w.loot && !w.credit && !w.native);
    d.placed = true, d.hit = d.loot_on = false, d.distance = 140;
    // An enemy of the open world: near is enough while shared, our own blow otherwise.
    d.from_stage = false;
    CHECK(!loot::worth(d).native);
    d.distance = 79;
    CHECK(loot::worth(d).native);
    d.shared = false;
    CHECK(!loot::worth(d).native);
    // The host's kill alone never pays experience without an enemy of our own behind it.
    d.shared = d.loot_on = true, d.native = false, d.distance = 5;
    w = loot::worth(d);
    CHECK(!w.loot && !w.credit && !w.native);
    // Too far for loot; a boss; not in the world; a place that is no number.
    d = loot::Death{};
    d.here = d.hit = d.loot_on = d.twins_work = true;
    d.distance = 31;
    CHECK(!loot::worth(d).loot && !loot::worth(d).credit);
    d.distance = 1, d.native = d.shared = d.boss = true;
    CHECK(!loot::worth(d).loot && !loot::worth(d).native);
    d.boss = d.here = false;
    CHECK(!loot::worth(d).loot && !loot::worth(d).native);
    d.here = true, d.distance = std::numeric_limits<float>::quiet_NaN();
    CHECK(!loot::worth(d).loot && !loot::worth(d).native);
    // No twins from our server: our own enemy still counts.
    d.distance = 1, d.twins_work = false;
    CHECK(!loot::worth(d).loot && loot::worth(d).native);
}

void test_loot_limits() {
    loot::Budget b(3, 1000);
    CHECK(b.take(0) && b.take(10) && b.take(20) && !b.take(30) && !b.take(999));
    CHECK(b.take(1000) && !b.take(1001));  // only the first one is old enough
    loot::TwinSupply s;
    CHECK(!s.missed() && !s.missed());
    s.came();  // one that came starts the count over
    CHECK(!s.missed() && !s.missed() && s.works());
    CHECK(s.missed() && !s.works());
    CHECK(!s.missed());  // said once
    s.came();
    CHECK(!s.works());  // off for the session
}

void test_loot_messages() {
    const uint32_t own = 0xA0100001, twin = 0xB0100223;
    const float pos[3] = {-1000.5f, 40.0f, 2000.25f};
    const auto s = loot::spawn_request(54107, pos);
    CHECK(s.size() == 58 && loot::get<uint32_t>(s, 0) == 54107 && loot::get<uint32_t>(s, 8) == 0);
    CHECK(loot::get<float>(s, 0x0C) == pos[0] && loot::get<float>(s, 0x14) == pos[2]);
    CHECK(loot::get<float>(s, 0x18) == 0.0f && loot::get<float>(s, 0x20) == 0.0f && loot::get<float>(s, 0x24) == 1.0f);
    CHECK(loot::get<float>(s, 0x28) == 1.0f && loot::get<float>(s, 0x30) == 1.0f && s[0x34] == 1 && s[0x35] == 33);
    CHECK(loot::get<uint32_t>(s, 0x36) == 0);

    const auto weak = loot::weaken_request(twin), lower = loot::lower_request(twin, 6);
    CHECK(weak.size() == 15 && weak[8] == 0 && loot::get<int32_t>(weak, 9) == 1 && weak[13] == 1 && weak[14] == 0);
    CHECK(lower.size() == 15 && lower[8] == 0 && loot::get<int32_t>(lower, 9) == -6 && lower[13] == 0);

    const auto shot = loot::projectile_request(twin, own, pos);
    CHECK(shot.size() == 44 && loot::get<uint32_t>(shot, 0) == twin && loot::get<uint32_t>(shot, 4) == own);
    CHECK(loot::get<float>(shot, 12) == pos[0] && loot::get<float>(shot, 24) == 0.0f && loot::get<float>(shot, 32) == 1.0f);
    CHECK(loot::get<uint32_t>(shot, 36) == loot::kProjectile);

    // The answer names it by its kind, no second key and our key; anything else is not ours. As logged: 275 B, shape 2.
    loot::Bytes ack(275);
    loot::put(ack, 0x00, own);
    loot::put(ack, 0x15, own);
    loot::put(ack, 0x6E, loot::kProjectile);
    loot::put(ack, 0x76, own);
    loot::put(ack, 0x7A, uint32_t{0x00030007});
    ack[0x7E] = 2;
    CHECK(loot::created_projectile(ack, own) == 0x00030007u);
    CHECK(!loot::created_projectile(ack, own + 1));
    CHECK(!loot::created_projectile(std::span(ack).first(0x7D), own));  // the index is cut off
    CHECK(!loot::created_projectile({}, own));
    const auto hit = loot::projectile_hit(7, own, twin, pos);
    CHECK(hit.size() == 28 && loot::get<uint32_t>(hit, 0) == own && loot::get<uint32_t>(hit, 4) == 7);
    CHECK(loot::get<uint32_t>(hit, 8) == own && loot::get<uint32_t>(hit, 12) == twin && loot::get<float>(hit, 24) == pos[2]);

    // HP answers: only what is left after the weakening.
    loot::Bytes hp(92);
    int64_t left = 0;
    loot::put(hp, 4, loot::kStatHp);
    loot::put(hp, 8, int64_t{7340});
    loot::put(hp, 0x18, int64_t{734000});
    CHECK(loot::weakened_hp(hp, left) && left == 7340);
    loot::put(hp, 8, int64_t{734000});
    CHECK(!loot::weakened_hp(hp, left));
    loot::put(hp, 8, int64_t{0});
    CHECK(!loot::weakened_hp(hp, left));
    loot::put(hp, 8, int64_t{7340});
    loot::put(hp, 4, uint32_t{0xF4241});  // another stat
    CHECK(!loot::weakened_hp(hp, left));
    CHECK(!loot::weakened_hp(std::span(hp).first(0x1F), left));

    loot::Bytes dead(19);
    loot::put(dead, 0, twin);
    loot::put(dead, 4, own);
    dead[8] = 8;
    CHECK(loot::died_by_us(dead, own) && !loot::died_by_us(dead, own + 1) && !loot::died_by_us(dead, 0));
    dead[8] = 16;  // KillCheatReq
    CHECK(!loot::died_by_us(dead, own));
    CHECK(!loot::died_by_us(std::span(dead).first(8), own));
}

void test_loot_blows() {
    const uint32_t own = 0xA0100001, copy = 0xB01F0004, twin = 0xB0100223;
    const float pos[3] = {-1000.5f, 40.0f, 2000.25f};
    const auto real = loot_test_blow(own, {copy, copy + 1});
    const auto b = loot::read_blow(real);
    CHECK(b && b->action && b->count == 2 && b->entries == 0x297);
    if (!b) return;
    CHECK(loot::blow_target(real, *b, 0) == copy && loot::blow_target(real, *b, 1) == copy + 1);

    // One target left, ours, where it stands in our world; what the blow is stays as it was.
    const auto aimed = loot::aim_blow(real, *b, twin, pos);
    const auto a = loot::read_blow(aimed);
    CHECK(a && a->count == 1 && loot::blow_target(aimed, *a, 0) == twin);
    CHECK(std::memcmp(aimed.data(), real.data(), b->entries) == 0);
    for (size_t at : {0x04, 0x4C, 0xC4}) CHECK(std::memcmp(aimed.data() + b->entries + at, pos, 12) == 0);
    CHECK(loot::get<float>(aimed, b->entries + 0xE6 + 4) == pos[1] + 1.0f);
    CHECK(std::memcmp(aimed.data() + b->entries + 0xF2, real.data() + b->entries + 0xF2, loot::kEntry - 0xF2) == 0);

    // A copy that rode or grappled something: that parent is not one of our world.
    auto ridden = real;
    loot::put(ridden, b->entries + move_parent::kParent, uint64_t{0xA0100001});
    const auto off = loot::aim_blow(ridden, *b, twin, pos);
    CHECK(!move_parent::has_parent(off, b->entries));
    CHECK(std::memcmp(off.data() + b->entries + 0x4C, pos, 12) == 0 && std::memcmp(off.data() + b->entries + 0xC4, pos, 12) == 0);
    CHECK(std::memcmp(off.data() + b->entries + 0xB4, real.data() + b->entries + 0x10, 16) == 0);

    // The same by a projectile: 11 B longer, still exactly a blow.
    const auto shot = loot::aim_projectile(real, *b, 0x00030007, own + 1, twin, pos);
    const auto p = loot::read_blow(shot);
    CHECK(shot.size() == aimed.size() + 11 && p && !p->action && p->count == 1);
    if (!p) return;
    CHECK(loot::blow_target(shot, *p, 0) == twin && loot::get<uint32_t>(shot, 1) == own + 1);
    const size_t c = loot::kAccessor;
    CHECK(shot[c] == 1 && loot::get<uint32_t>(shot, c + 1) == own + 1 && loot::get<uint32_t>(shot, c + 5) == 0x00030007);
    CHECK(loot::get<uint32_t>(shot, c + 9) == loot::kProjectile && loot::get<uint32_t>(shot, c + 19) == own + 1);
    // From an arrow of ours as well.
    const auto arrow = loot_test_blow(own, {copy}, false);
    const auto ab = loot::read_blow(arrow);
    CHECK(ab && !ab->action && loot::aim_projectile(arrow, *ab, 1, own, twin, pos).size() == arrow.size());

    // Not exactly a blow: nothing is built from it.
    CHECK(!loot::read_blow({}));
    CHECK(!loot::read_blow(std::span(real).first(real.size() - 1)));
    CHECK(!loot::read_blow(std::span(real).first(b->entries)));  // no target
    auto bad = real;
    bad[0] = 1;  // part of a split one
    CHECK(!loot::read_blow(bad));
    bad = real, bad[loot::kAccessor] = 3;
    CHECK(!loot::read_blow(bad));
    bad = real;
    loot::put(bad, b->tail, uint16_t{2});  // another tag: its data has another size
    CHECK(!loot::read_blow(bad));
    CHECK(!loot::read_blow(loot_test_blow(own, std::vector<uint32_t>(31, copy))));
}

void test_loot_kill() {
    using Do = loot::Kill::Do;
    {  // Everything answers: weakened, then exactly to 1 HP, then our blow at once.
        loot::Kill k(1000, 1300);
        CHECK(k.next(1000, true, true) == Do::Weaken && k.next(1000, true, true) == Do::Nothing && !k.ready(1000));
        k.on_hp(7340);
        CHECK(k.next(1005, true, true) == Do::Lower && k.points() == 6);
        k.on_hp(7340);  // the same answer again: lowering twice would leave it at 0, stunned
        CHECK(k.next(1005, true, true) == Do::Blow && k.last_way() == loot::Way::Blow);
        CHECK(k.next(1006, true, true) == Do::Nothing);
        k.on_dead();
        CHECK(k.next(1010, true, true) == Do::Over && k.dead());
    }
    {  // Nothing answers: each way once, 600 ms apart, then the command, and an end before 4 s.
        loot::Kill k(1000, 2900);
        std::vector<std::pair<Do, uint64_t>> sent;
        uint64_t over = 0;
        for (uint64_t t = 1000; t < 9000 && !over; t += 10) {
            for (;;) {
                const Do d = k.next(t, true, true);
                if (d == Do::Nothing) break;
                if (d == Do::Over) {
                    over = t;
                    break;
                }
                sent.push_back({d, t - 1000});
            }
        }
        const std::vector<std::pair<Do, uint64_t>> want = {
            {Do::Weaken, 0}, {Do::Blow, 150}, {Do::Projectile, 750}, {Do::Cheat, 2900}, {Do::Cheat, 3500}};
        CHECK(sent == want && over == 5000);
    }
    {  // No blow of ours to repeat: the projectile at once. Never the command on a quest's enemy.
        loot::Kill k(0, 0);
        CHECK(k.next(0, false, true) == Do::Weaken && k.next(150, false, true) == Do::Projectile);
        bool cheated = false;
        for (uint64_t t = 150; t < 3990; t += 10) cheated |= k.next(t, true, true) != Do::Nothing;
        CHECK(!cheated && k.next(4000, true, true) == Do::Over);
        // A way that becomes possible later is still tried.
        loot::Kill late(0, 0);
        CHECK(late.next(0, false, false) == Do::Weaken && late.next(300, false, false) == Do::Nothing);
        CHECK(late.next(500, false, true) == Do::Projectile);
    }
    {  // Answers out of order: HP before we weakened it does not count, a late one lowers it after the blow.
        loot::Kill k(0, 0);
        k.on_hp(7340);
        CHECK(k.next(0, true, false) == Do::Weaken && k.next(1, true, false) == Do::Nothing);
        CHECK(k.next(160, true, false) == Do::Blow);
        k.on_hp(7340);
        CHECK(k.next(170, true, false) == Do::Lower && k.next(171, true, false) == Do::Nothing);
        // 1 HP or less left already: nothing to lower.
        loot::Kill weak(0, 0);
        CHECK(weak.next(0, false, false) == Do::Weaken);
        weak.on_hp(1900);
        CHECK(weak.next(1, false, false) == Do::Nothing);
        // Dead before anything was sent.
        loot::Kill gone(0, 1300);
        gone.on_dead();
        CHECK(gone.next(0, true, true) == Do::Over);
    }
    {  // The next real blow of ours counts as that way.
        loot::Kill k(0, 0);
        CHECK(k.next(0, false, true) == Do::Weaken && k.next(150, false, true) == Do::Projectile && k.ready(150));
        CHECK(k.last_way() == loot::Way::Projectile);
        k.on_blow();
        CHECK(k.last_way() == loot::Way::Blow);
    }
    loot::Ways ways;
    for (int i = 0; i < 8; ++i) {
        CHECK(ways.worth_it(loot::Way::Blow));
        ways.tried(loot::Way::Blow);
    }
    CHECK(!ways.worth_it(loot::Way::Blow) && ways.worth_it(loot::Way::Projectile));
    ways.worked(loot::Way::Blow);  // it does after all (a real blow of ours given to it)
    CHECK(ways.worth_it(loot::Way::Blow));
}

// ---- the module in the pretend game

constexpr uint32_t kLootOwn = 0xA0100001, kLootCopy = 0xB01F0004, kLootOurs = 0xB0100333, kLootTwin = 0xB0100777;
constexpr uint32_t kLootVariant = 54107;

size_t loot_asked(uint16_t op, uint32_t victim = 0) {
    return static_cast<size_t>(std::count_if(loot_game::asked.begin(), loot_game::asked.end(), [&](const auto& p) {
        return p.op == op && (!victim || loot::get<uint32_t>(p.payload, 0) == victim);
    }));
}
bool loot_from_server(uint16_t op, const loot::Bytes& payload) {
    auto p = net::make_packet(op, payload);
    return net::loot_filter_s2c(p.data(), static_cast<uint16_t>(p.size()));
}
// The load of a new enemy; true = our client never sees it.
bool loot_load(uint32_t key, const float pos[3]) {
    loot::Bytes b(0x80 + 48);
    loot::put(b, 0, static_cast<uint16_t>(b.size() - 2));
    b[2] = 3;
    loot::put(b, 3, key);
    loot::put(b, 0x18, kLootVariant);
    std::memcpy(b.data() + 0x80, pos, 12);
    for (size_t i = 0; i < 3; ++i) loot::put(b, 0x80 + 28 + 4 * i, 1.0f);
    std::memset(b.data() + 0x80 + 40, 0xFF, 8);
    return loot_from_server(net::kOpActorLoadDataAck, b);
}
bool loot_dead(uint32_t key, uint8_t reason) {
    loot::Bytes b(19);
    loot::put(b, 0, key);
    loot::put(b, 4, kLootOwn);
    b[8] = reason;
    return loot_from_server(net::kOpNotifyHandleDeadAck, b);
}
void loot_hit(uint32_t copy) {
    const auto p = net::make_packet(net::kOpDoFrameEventReq, loot_test_blow(kLootOwn, {copy}));
    net::loot_observe_c2s(p.data(), p.size());
}
void loot_run(uint64_t for_ms) {
    for (const uint64_t end = loot_game::clock + for_ms; loot_game::clock < end; loot_game::clock += 10) net::loot_tick();
}
bool loot_die(uint32_t copy) { return net::loot_on_copy_died(copy, kLootVariant, 0); }

constexpr float kLootAt[3] = {500.0f, 40.0f, -700.0f}, kLootHome[3] = {520.0f, 41.0f, -690.0f};

// A new session: the copy we fight stands in front of us.
void loot_new_game(net::StoryRole role) {
    loot_game::clock += 1000000;
    loot_game::posts = true;
    loot_game::on_request = nullptr;
    loot_game::hidden.reset();
    net::loot_reset();
    net::g_twins.clear();
    net::g_pending.clear();
    net::g_killed.clear();
    net::g_places.clear();
    net::g_blow.clear();
    net::g_supply = {};
    net::g_ways = {};
    net::loot_set_enabled(true);
    net::g_story_role = role;
    loot_game::actors = {{kLootOwn, {498.0f, 40.0f, -700.0f}}};
    for (uint32_t i = 0; i < 20; ++i) loot_game::actors[kLootCopy + i] = {kLootAt[0], kLootAt[1], kLootAt[2]};
    loot_game::asked.clear();
    loot_game::shown.clear();
}

void test_loot_twin_module() {
    using namespace net;
    // An enemy only the host has: its twin never shows, not even when its load is here before the request returns.
    loot_new_game(StoryRole::Off);
    loot_hit(kLootCopy);
    bool shown = false;
    loot_game::on_request = [&](uint16_t op) {
        if (op == kOpSpawnCharacterCheatReq) shown = !loot_load(kLootTwin, kLootAt);
    };
    CHECK(loot_die(kLootCopy) && !shown && loot_asked(kOpSpawnCharacterCheatReq) == 1);
    CHECK(loot_die(kLootCopy) && loot_asked(kOpSpawnCharacterCheatReq) == 1);  // the same death again
    // The other player goes while it is being killed: it dies now, not when they are back.
    loot_run(100);
    CHECK(loot_asked(kOpVaryStatCheatReq, kLootTwin) == 1 && loot_asked(kOpKillCheatReq) == 0);
    loot_reset();
    CHECK(loot_asked(kOpKillCheatReq, kLootTwin) == 1);
    CHECK(loot_dead(kLootTwin, 16));
    loot_reset();
    loot_run(20000);
    CHECK(loot_asked(kOpKillCheatReq) == 1);

    // A twin that will not die is asked for its death four times, counting those that went out.
    loot_new_game(StoryRole::Off);
    loot_hit(kLootCopy);
    CHECK(loot_die(kLootCopy) && loot_load(kLootTwin, kLootAt));
    loot_game::posts = false;
    loot_run(30000);
    CHECK(g_twins.count(kLootTwin) == 1);
    loot_game::posts = true;
    loot_game::asked.clear();
    loot_run(30000);
    CHECK(loot_asked(kOpKillCheatReq, kLootTwin) == 4 && g_twins.empty());

    // A quest's own enemy behind the copy: first it dies, then its twin gives the loot, once.
    loot_new_game(StoryRole::Guest);
    CHECK(!loot_load(kLootOurs, kLootHome));
    loot_game::hidden = HiddenTwin{kLootOurs, true};
    loot_hit(kLootCopy);
    CHECK(loot_die(kLootCopy) && loot_keeps_copy(kLootCopy) && loot_die(kLootCopy));
    loot_run(500);
    CHECK(loot_asked(kOpSpawnCharacterCheatReq) == 0 && loot_asked(kOpDoFrameEventReq, 0) == 1);
    CHECK(!loot_dead(kLootOurs, 8) && loot_asked(kOpSpawnCharacterCheatReq) == 1);
    CHECK(!loot_dead(kLootOurs, 8) && loot_die(kLootCopy));
    CHECK(loot_load(kLootTwin, kLootAt) && loot_asked(kOpKillCheatReq, kLootTwin) == 1);
    loot_dead(kLootTwin, 16);
    loot_run(20000);
    CHECK(loot_asked(kOpSpawnCharacterCheatReq) == 1 && loot_asked(kOpKillCheatReq) == 1 && loot_asked(kOpKillCheatReq, kLootOurs) == 0);

    // It could not be killed: it comes back with its loot, so its copy gives none, and it can die with the next copy.
    loot_new_game(StoryRole::Guest);
    loot_load(kLootOurs, kLootHome);
    loot_game::hidden = HiddenTwin{kLootOurs, true};
    loot_hit(kLootCopy);
    CHECK(loot_die(kLootCopy));
    loot_run(4100);
    CHECK(loot_asked(kOpSpawnCharacterCheatReq) == 0 && loot_asked(kOpKillCheatReq) == 0 && !loot_keeps_copy(kLootCopy));
    CHECK(loot_game::shown.size() == 2 && loot_game::shown[1].op == kOpRemoveLootableAck);
    CHECK(g_killed.empty());
    // The other player goes in the middle of it: with the next one it can die too.
    loot_hit(kLootCopy + 1);
    CHECK(loot_die(kLootCopy + 1));
    loot_run(50);
    loot_reset();
    loot_hit(kLootCopy + 2);
    CHECK(loot_die(kLootCopy + 2));
    loot_game::asked.clear();
    loot_run(50);
    CHECK(loot_asked(kOpVaryStatCheatReq, kLootOurs) == 1);

    // Quests not shared, or its place is not known: it is not touched, and keeps its loot.
    for (const StoryRole role : {StoryRole::Off, StoryRole::Guest}) {
        loot_new_game(role);
        if (role == StoryRole::Off) loot_load(kLootOurs, kLootHome);
        loot_game::hidden = HiddenTwin{kLootOurs, true};
        loot_hit(kLootCopy);
        CHECK(!loot_die(kLootCopy));
        loot_run(5000);
        CHECK(loot_game::asked.empty());
    }

    // The host kills while our game stands in a menu: what never went out does not turn anything off for the session.
    loot_new_game(StoryRole::Off);
    loot_game::posts = false;
    for (uint32_t i = 0; i < 10; ++i) {
        loot_hit(kLootCopy + i);
        CHECK(loot_die(kLootCopy + i));
    }
    loot_run(20000);
    CHECK(g_supply.works());
    loot_game::posts = true;
    // But three that went out and no twin came do.
    for (uint32_t i = 10; i < 13; ++i) {
        loot_hit(kLootCopy + i);
        CHECK(loot_die(kLootCopy + i));
    }
    loot_run(20000);
    CHECK(!g_supply.works());
    loot_hit(kLootCopy + 13);
    CHECK(!loot_die(kLootCopy + 13));

    // The same for the ways to kill with credit.
    loot_new_game(StoryRole::Guest);
    loot_game::hidden = HiddenTwin{kLootOurs, false};
    for (const bool posts : {false, true}) {
        loot_game::posts = posts;
        loot_game::asked.clear();
        for (uint32_t i = 0; i < 9; ++i) {
            loot_hit(kLootCopy + i);
            loot_game::hidden->key = kLootOurs + i;
            g_done.clear();
            g_killed.clear();
            loot_die(kLootCopy + i);
            loot_run(5000);
        }
        CHECK(loot_asked(kOpAttackByCollisionReq) == (posts ? 8u : 9u) && g_ways.worth_it(loot::Way::Projectile) == !posts);
    }
    loot_new_game(StoryRole::Off);
}

void test_loot_request() {
    test_loot_worth();
    test_loot_limits();
    test_loot_messages();
    test_loot_blows();
    test_loot_kill();
    test_loot_twin_module();
}
