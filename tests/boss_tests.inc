// Two games, each with its own boss, that exchange messages through a link with delay, repeats and
// reordering. The game's side of it: what its server does to a boss and what it tells.
struct BossGame {
    static constexpr uint32_t kKey = 0xB0100500, kStage = 0x1234ABCD, kBoss = 60010;
    boss::Fights fights;
    uint32_t key = kKey;
    int64_t max, hp, min = 0;       // x1000; min: its stage does not let it fall further
    bool dead = false, up = true, drops = false;  // drops: our injections are lost
    bool refuses = false;           // guest_hits_finish says no
    int phases = 0;                 // recovers this many times instead of dying
    std::deque<std::pair<uint64_t, int64_t>> asked;  // our injections, when they land; 0: the native hit
    double dealt = 0;               // by our player, of the maximum
    int64_t lowest = 0;             // the least HP an injection of ours left (0: none yet)
    int asks = 0, finishing = 0;
    double finished_from = 0;       // the most HP left when the native hit was asked for
    std::vector<std::string> notes;

    BossGame(uint32_t seed, int64_t maximum) : fights(seed), max(maximum), hp(maximum) {}
    void load(uint64_t now) {
        dead = false, hp = max;
        fights.on_load(key, kStage, kBoss, 1, "Ludvig", now);
    }
    void lose(int64_t x, uint64_t now) {
        hp = std::max(min, hp - x);
        fights.on_hp(key, hp, max, true, now);
    }
    void hit(int64_t x, uint64_t now, bool receipt_first = false) {
        if (dead) return;
        const int64_t before = hp;
        if (receipt_first) fights.on_receipt(key, x, now);
        lose(x, now);
        if (!receipt_first) fights.on_receipt(key, x, now);
        dealt += static_cast<double>(before - hp) / static_cast<double>(max);
        if (hp > 0) return;
        if (phases > 0) {
            --phases;
            hp = max;
            fights.on_hp(key, hp, max, false, now);
        } else {
            dead = true;
            fights.on_dead(key, now);
        }
    }
    void run(uint64_t now) {
        while (!asked.empty() && asked.front().first <= now) {
            const int64_t x = asked.front().second;
            asked.pop_front();
            if (dead) continue;
            if (x) {
                lose(x, now);
                lowest = lowest ? std::min(lowest, hp) : hp;
            } else {  // guest_hits_finish: down to 1 HP, then a blow of our player's
                if (hp > 1000) lose(hp - 1000, now);
                hit(50000, now);
            }
        }
        for (const auto& o : fights.step(up, now)) {
            CHECK(o.key == key && o.hp >= 0);
            if (o.hp == 0) ++finishing, finished_from = std::max(finished_from, left());
            ++asks;
            if (o.hp == 0 && refuses) {
                fights.order_refused(o);
                continue;
            }
            if (!drops) asked.emplace_back(now + 60, int64_t{o.hp} * 1000);
        }
        for (auto& n : fights.take_notes()) notes.push_back(std::move(n));
    }
    boss::Report report(uint64_t now) {
        const auto m = fights.take_message(now + 60000);
        const auto r = m ? boss::decode(*m) : std::nullopt;
        CHECK(r && r->size() == 1);
        return r && r->size() == 1 ? (*r)[0] : boss::Report{};
    }
    double left() const { return static_cast<double>(hp) / static_cast<double>(max); }
    int count(const char* text) const {
        return static_cast<int>(std::count_if(notes.begin(), notes.end(), [&](const auto& n) { return n.find(text) != std::string::npos; }));
    }
};

struct BossDuo {
    BossGame a{11, 500'000'000}, b{22, 740'000'000};
    uint64_t now = 1'000'000;
    uint32_t rng = 7;
    bool link = true, rough = true;  // rough: some messages come twice, some late
    std::deque<std::pair<uint64_t, std::vector<uint8_t>>> to_a, to_b;

    explicit BossDuo(bool loaded = true) {
        if (loaded) a.load(now), b.load(now);
    }
    uint32_t dice(uint32_t n) {
        rng = rng * 1664525 + 1013904223;
        return (rng >> 12) % n;
    }
    void carry(BossGame& from, BossGame& to, std::deque<std::pair<uint64_t, std::vector<uint8_t>>>& pipe) {
        if (auto m = from.fights.take_message(now); m && link) {
            pipe.emplace_back(now + 40 + (rough ? dice(400) : 0), *m);
            if (rough && dice(4) == 0) pipe.emplace_back(now + 40 + dice(900), *m);
        }
        for (size_t i = 0; i < pipe.size();) {
            if (pipe[i].first > now) {
                ++i;
                continue;
            }
            auto reports = boss::decode(pipe[i].second);
            CHECK(reports);
            if (link && reports) to.fights.on_message(std::move(*reports), now);
            pipe.erase(pipe.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    void run(uint64_t ms) {
        for (const uint64_t until = now + ms; now < until; now += 10) {
            a.run(now), b.run(now);
            carry(a, b, to_b), carry(b, a, to_a);
        }
    }
    void cut() {
        link = false;
        to_a.clear(), to_b.clear();
        a.fights.on_link_lost(), b.fights.on_link_lost();
    }
};

void test_boss() {
    const auto near = [](double x, double y, double by = 0.002) { return std::abs(x - y) <= by; };
    {   // wire: exact, and nothing but what we would send ourselves
        boss::Report r{1, 2, 3, 4, 5, 0.25, 0.5, boss::kFighting | boss::kDown, "Ludvig"};
        const auto b = boss::encode({r, r});
        const auto d = boss::decode(b);
        CHECK(d && d->size() == 2 && (*d)[1].stage == 1 && (*d)[1].variant == 2 && (*d)[1].sub == 3);
        CHECK((*d)[1].fight == 4 && (*d)[1].with == 5 && near((*d)[1].dealt, 0.25) && near((*d)[1].hp, 0.5));
        CHECK((*d)[1].flags == 5 && (*d)[1].name == "Ludvig");
        for (size_t n = 0; n < b.size(); ++n) CHECK(!boss::decode({b.begin(), b.begin() + static_cast<std::ptrdiff_t>(n)}));
        const auto bad = [&](size_t at, uint8_t v) {
            auto c = b;
            c[at] = v;
            return !boss::decode(c);
        };
        CHECK(bad(0, 9) && bad(0, 1) && bad(13, 0) && bad(28, 0xFF) && bad(29, 0x80) && bad(30, 200) && bad(31, 7));
        CHECK(boss::decode(boss::encode({}))->empty());
        r.name = std::string(300, 'x'), r.dealt = 1e30, r.hp = -3;
        const auto c = boss::decode(boss::encode(std::vector<boss::Report>(20, r)));
        CHECK(c && c->size() == boss::kMaxReports && (*c)[0].name.size() == boss::kMaxName && (*c)[0].hp == 0);
    }
    for (const uint32_t seed : {1u, 2u, 3u, 4u, 5u}) {  // both hit at once: each boss loses the sum, nothing comes back
        BossDuo d;
        d.rng = seed;
        for (int i = 0; i < 60; ++i) {
            if (d.dice(2)) d.a.hit(1'000'000 + d.dice(3000) * 1000, d.now, d.dice(2) != 0);
            if (d.dice(2)) d.b.hit(1'000'000 + d.dice(6000) * 1000, d.now, d.dice(2) != 0);
            d.run(200 + d.dice(600));
        }
        d.run(5000);
        const double sum = d.a.dealt + d.b.dealt;
        CHECK(sum > 0.2 && sum < 0.85);
        // The one that heard of the other's fight before its own first blow may count up to that blow less.
        CHECK(near(d.a.left(), 1 - sum, 0.012) && near(d.b.left(), 1 - sum, 0.012));
        CHECK(d.a.count("fighting \"Ludvig\" (0xB0100500) too") == 1 && d.b.count("began") == 1);
        const double a = d.a.left(), b = d.b.left();
        d.run(20000);  // nothing goes on by itself
        CHECK(a == d.a.left() && b == d.b.left());
    }
    {   // only one of us hits: it comes off the other's, and never back
        BossDuo d;
        for (int i = 0; i < 20; ++i) d.a.hit(10'000'000, d.now), d.run(500);
        d.b.fights.on_struck_us(d.b.key, d.now);  // B is only being hit: it does not even know its HP
        d.run(8000);
        CHECK(near(d.a.left(), 0.6) && near(d.b.left(), 0.6));
        CHECK(d.a.asked.empty() && d.a.lowest == 0 && d.b.dealt == 0);
        CHECK(d.b.report(d.now).dealt == 0);
        CHECK(d.a.fights.own_here(BossGame::kBoss, d.now) && d.a.fights.fight_until() > d.now && d.a.fights.bars(d.now).empty());
    }
    {   // one falls: the other is brought down, never below its last bit by us, and finished by a native hit
        BossDuo d;
        d.b.hit(1'000'000, d.now);
        d.run(1000);
        for (int i = 0; i < 100 && !d.a.dead; ++i) d.a.hit(9'000'000, d.now), d.run(300);
        CHECK(d.a.dead);
        d.run(15000);
        CHECK(d.b.dead && d.b.finishing == 1 && d.b.lowest >= d.b.max / 50);
        CHECK(d.b.count("fell: ours is brought") == 1 && d.a.finishing == 0);
        // The same boss met again is a new fight, for both.
        d.a.key = d.b.key = 0xB0200500;
        d.a.load(d.now), d.b.load(d.now);
        d.run(1000);
        d.a.hit(1'000'000, d.now), d.b.hit(1'000'000, d.now);
        d.run(10000);
        CHECK(d.a.left() > 0.99 && d.b.left() > 0.99);
    }
    {   // its phases: ours goes through them all once theirs fell for good
        BossDuo d;
        d.a.phases = 1, d.b.phases = 1;
        d.b.hit(1'000'000, d.now);
        d.run(1000);
        for (int i = 0; i < 200 && !d.a.dead; ++i) d.a.hit(20'000'000, d.now), d.run(300);
        CHECK(d.a.dead && !d.b.dead && d.b.phases == 1);  // held at its last bit: a phase is never forced
        d.run(40000);
        CHECK(d.b.dead && d.b.phases == 0 && d.b.finished_from < 0.11);
    }
    {   // it changes phase here first: theirs is not dragged along, ours does not lose the next one
        BossDuo d;
        d.a.phases = 1, d.b.phases = 1;
        for (int i = 0; i < 50 && d.a.phases; ++i) d.a.hit(20'000'000, d.now), d.b.hit(1'000'000, d.now), d.run(400);
        d.run(5000);
        CHECK(!d.a.dead && d.a.left() > 0.9 && d.b.phases == 1 && d.b.finishing == 0 && d.b.left() < 0.11);
    }
    for (const bool goes : {true, false}) {  // a boss that never dies: its stage takes over at its last bit
        BossDuo d;
        d.a.min = 1000;
        d.b.hit(1'000'000, d.now);
        d.run(1000);
        while (d.a.hp > d.a.min) d.a.hit(20'000'000, d.now), d.run(300);
        d.run(3000);
        CHECK(!d.b.dead && d.b.finishing == 0);  // not beaten yet, for all we know
        d.a.fights.on_cutscene(77, true, d.now);
        d.run(5000);
        d.a.fights.on_cutscene(77, false, d.now);
        if (goes) d.a.fights.on_removed(d.a.key, d.now);
        d.run(5000);
        CHECK(d.b.dead == goes);
        d.run(15000);
        CHECK(d.b.dead);
    }
    {   // the finishing hit does nothing (a parry, a barrier): three tries, then it is our player's
        BossDuo d;
        d.b.min = 5'000'000;
        d.a.hit(20'000'000, d.now), d.b.hit(1'000'000, d.now);
        d.run(2000);
        d.a.hit(d.a.max, d.now);
        d.b.refuses = true;  // a menu or a cutscene meanwhile: none of the three
        d.run(40000);
        CHECK(d.b.finishing > boss::kFinishTries && d.b.count("would not fall") == 0);
        d.b.refuses = false, d.b.finishing = 0;
        d.b.fights.on_struck_us(d.b.key, d.now);
        d.run(30000);
        d.b.fights.on_struck_us(d.b.key, d.now);
        d.run(30000);
        CHECK(!d.b.dead && d.b.finishing == boss::kFinishTries && d.b.count("would not fall") == 1);
        CHECK(d.b.report(d.now).hp <= d.b.left() + 0.001);  // brought down further than they dealt: not told as more HP
    }
    for (const bool recovers : {false, true}) {  // A dies and starts again while B fights on: no old damage at once, then down to B's
        BossDuo d;
        for (int i = 0; i < 25; ++i) d.a.hit(4'000'000, d.now), d.b.hit(12'000'000, d.now), d.run(400);
        d.run(6000);
        const double b = d.b.left();
        CHECK(near(b, 1 - d.a.dealt - d.b.dealt, 0.02) && near(d.a.left(), b, 0.02) && b < 0.45);
        d.a.fights.on_own_death();
        d.run(2000);
        if (recovers) {  // where it stands
            d.a.hp = d.a.max;
            d.a.fights.on_hp(d.a.key, d.a.hp, d.a.max, false, d.now);
        } else {
            d.a.fights.on_removed(d.a.key, d.now);
        }
        d.run(3000);
        CHECK(near(d.b.left(), b, 1e-9) && d.b.finishing == 0);
        d.a.fights.on_own_up();
        if (!recovers) d.a.key = 0xB0200500, d.a.load(d.now);
        d.run(3000);
        CHECK(d.a.left() == 1);
        d.b.hit(1'000'000, d.now), d.a.hit(1'000'000, d.now);
        d.run(2000);
        CHECK(d.a.left() > 0.99);
        d.run(20000);
        CHECK(near(d.a.left(), d.b.left(), 0.005) && d.a.count("ahead of us") == 1 && d.b.count("ahead of us") == 0);
    }
    {   // A is brought back to life where it fell and strikes on: the same fight for both
        BossDuo d;
        d.a.hit(1'000'000, d.now), d.b.hit(1'000'000, d.now);
        d.run(4000);
        d.a.fights.on_own_death();
        d.run(2000);
        d.b.hit(30'000'000, d.now);
        d.run(5000);
        CHECK(near(d.a.left(), 1 - 2.0 / 740));
        d.a.fights.on_own_up();
        d.a.hit(1'000'000, d.now);
        d.run(5000);
        CHECK(near(d.a.left(), 1 - 33.0 / 740) && near(d.b.left(), 1 - 33.0 / 740));
    }
    {   // both die: neither new boss hears of the old fight, whoever is back first
        BossDuo d;
        for (int i = 0; i < 25; ++i) d.a.hit(4'000'000, d.now), d.b.hit(12'000'000, d.now), d.run(400);
        d.run(6000);
        d.a.fights.on_own_death(), d.b.fights.on_own_death();
        d.run(5000);
        d.a.fights.on_own_up();
        d.a.hp = d.a.max;  // it recovers where it stands
        d.a.fights.on_hp(d.a.key, d.a.hp, d.a.max, false, d.now);
        CHECK(d.a.fights.take_notes().size() == 1);
        d.a.hit(1'000'000, d.now);
        d.run(8000);  // B lies there all that time
        d.b.fights.on_removed(d.b.key, d.now);
        d.b.key = 0xB0200500, d.b.fights.on_own_up();
        d.b.load(d.now);
        d.run(1000);
        d.b.hit(1'000'000, d.now);
        d.run(20000);
        CHECK(d.a.left() > 0.99 && d.b.left() > 0.99);
    }
    {   // both die and are up again; A starts over while B's old boss still stands there, not reset yet
        BossDuo d;
        for (int i = 0; i < 25; ++i) d.a.hit(4'000'000, d.now), d.b.hit(12'000'000, d.now), d.run(400);
        d.a.fights.on_own_death(), d.b.fights.on_own_death();
        d.b.fights.on_receipt(d.b.key, 1000, d.now);  // an arrow of before
        d.run(3000);
        const double old = d.b.left();
        d.a.fights.on_own_up(), d.b.fights.on_own_up();
        d.b.fights.on_struck_us(d.b.key, d.now);
        for (BossGame* g : {&d.a, &d.b}) {
            g->hp = g->max;
            g->fights.on_hp(g->key, g->hp, g->max, false, d.now);
            g->hit(1'000'000, d.now);
            d.run(6000);
            CHECK(g != &d.a || d.b.left() == old);  // nor does the old one lose any more
        }
        d.run(10000);
        CHECK(old < 0.5 && d.a.left() > 0.99 && d.b.left() > 0.99);
    }
    {   // both start again while the link is lost: all of the new fights counts, nothing of the old ones
        BossDuo d;
        for (int i = 0; i < 10; ++i) d.a.hit(4'000'000, d.now), d.b.hit(6'000'000, d.now), d.run(400);
        d.cut();
        for (int i = 0; i < 10; ++i) d.a.hit(9'000'000, d.now), d.b.hit(6'000'000, d.now), d.run(400);
        const double a = d.a.dealt, b = d.b.dealt;
        for (BossGame* g : {&d.b, &d.a}) {
            g->fights.on_removed(g->key, d.now);
            g->key = 0xB0200500;
            g->load(d.now);
            g->hit(20'000'000, d.now), d.run(1000);
        }
        d.link = true;
        d.run(15000);
        CHECK(near(d.a.left(), 1 - (d.a.dealt - a) - (d.b.dealt - b)) && near(d.a.left(), d.b.left()));
    }
    {   // B joins while striking without a pause: A has not heard of its last blows yet, they are not A's
        BossDuo d;
        for (int i = 0; i < 10; ++i) d.a.hit(15'000'000, d.now), d.run(400);
        for (int i = 0; i < 25; ++i) d.b.hit(i > 5 && i % 5 ? 10'000'000 : 100'000, d.now), d.run(200);
        d.run(15000);
        CHECK(near(d.b.left(), 1 - d.a.dealt - d.b.dealt) && near(d.a.left(), d.b.left()));
    }
    for (const uint32_t next : {9u, 11u}) {  // theirs is almost over when we begin: what counts is their next phase, or try
        boss::Fights f(3);
        f.on_load(1, 2, 3, 0, "x", 11000);
        const auto told = [&](uint32_t fight, double hp, uint8_t flags, uint64_t t) {
            f.on_message({boss::Report{2, 3, 0, fight, 0, 0, hp, flags, "x"}}, t);
        };
        told(9, 0.05, boss::kFighting, 11000);
        f.on_struck_us(1, 11000), f.on_hp(1, 100'000, 100'000, false, 11000);
        f.step(true, 12000);
        next == 9 ? told(9, 0.05, boss::kFighting | boss::kCutscene, 12000) : told(10, 1, boss::kFighting, 12000);
        f.step(true, 13000);
        for (uint64_t t = 13000; t < 20000; t += 500) {
            told(next, 1, boss::kFighting, t);
            CHECK(f.step(true, t).empty());
        }
    }
    {   // B starts while the link is lost, A has been at it for a while: both end up at the same
        BossDuo d;
        for (int i = 0; i < 10; ++i) d.a.hit(15'000'000, d.now), d.run(400);
        d.cut();
        for (int i = 0; i < 10; ++i) d.b.hit(12'000'000, d.now), d.run(400);
        d.link = true;
        d.run(15000);
        CHECK(near(d.a.left(), d.b.left(), 0.005) && d.a.left() < 0.55);
    }
    {   // A's game crashes and B wins meanwhile: A's next try is won too
        BossDuo d;
        d.a.hit(1'000'000, d.now), d.b.hit(1'000'000, d.now);
        d.run(3000);
        d.cut();
        d.a.fights = boss::Fights(77);
        d.b.hit(d.b.max, d.now);
        d.run(60000);
        d.link = true;
        d.a.load(d.now);
        d.run(3000);
        d.a.hit(1'000'000, d.now);
        d.run(15000);
        CHECK(d.b.dead && d.a.dead && d.a.finishing == 1);
    }
    {   // B wins while A lies dead: A's next try is won too, but only that one
        BossDuo d;
        for (int i = 0; i < 10; ++i) d.a.hit(4'000'000, d.now), d.b.hit(12'000'000, d.now), d.run(400);
        d.a.fights.on_own_death();
        d.a.fights.on_removed(d.a.key, d.now);
        while (!d.b.dead) d.b.hit(12'000'000, d.now), d.run(400);
        d.run(400000);
        d.a.key = 0xB0200500, d.a.fights.on_own_up();
        d.a.load(d.now);
        d.run(10000);
        CHECK(d.a.left() == 1);  // not before our player goes at it
        d.a.hit(1'000'000, d.now);
        d.run(15000);
        CHECK(d.a.dead && d.a.finishing == 1 && d.a.finished_from < 0.11);
        d.a.key = 0xB0300500;
        d.a.load(d.now);
        d.a.hit(1'000'000, d.now);
        d.run(15000);
        CHECK(d.a.left() > 0.99);
    }
    {   // a late one: B has been at it for a while, alone or before we were connected
        BossDuo d(false);
        d.b.load(d.now);
        for (int i = 0; i < 20; ++i) d.b.hit(20'000'000, d.now), d.run(400);
        CHECK(d.a.fights.bars(d.now).size() == 1 && near(d.a.fights.bars(d.now)[0].hp, d.b.left(), 0.03));
        CHECK(d.a.fights.bars(d.now)[0].name == "Ludvig" && !d.a.fights.own_here(BossGame::kBoss, d.now));
        d.a.load(d.now);
        CHECK(d.a.fights.bars(d.now).empty() && d.a.fights.own_here(BossGame::kBoss, d.now) && d.a.fights.fight_until() <= d.now);
        for (int i = 0; i < 20; ++i) d.a.hit(1'000'000, d.now), d.b.hit(1'000'000, d.now), d.run(400);
        d.run(5000);
        CHECK(near(d.a.left(), d.b.left(), 0.01) && d.a.left() < 0.42);
    }
    {   // A is lying dead when we connect: what it did in that try is not for B
        BossDuo d;
        d.link = false;
        for (int i = 0; i < 10; ++i) d.a.hit(15'000'000, d.now), d.b.hit(1'000'000, d.now), d.run(400);
        d.a.fights.on_own_death();
        d.link = true;
        d.run(8000);
        CHECK(d.b.left() > 0.98 && d.b.asks == 0);
    }
    {   // the link is lost in between, then B's boss falls while it is
        BossDuo d;
        for (int i = 0; i < 10; ++i) d.a.hit(4'000'000, d.now), d.b.hit(6'000'000, d.now), d.run(400);
        d.cut();
        for (int i = 0; i < 10; ++i) d.a.hit(4'000'000, d.now), d.b.hit(6'000'000, d.now), d.run(400);
        d.link = true;
        d.a.hit(4'000'000, d.now), d.b.hit(6'000'000, d.now);
        d.run(6000);
        CHECK(near(d.a.left(), 1 - d.a.dealt - d.b.dealt, 0.012) && near(d.b.left(), 1 - d.a.dealt - d.b.dealt, 0.012));
        d.cut();
        d.b.hit(d.b.max, d.now);
        d.run(60000);
        d.link = true;
        d.a.hit(1'000'000, d.now);
        d.run(15000);
        CHECK(d.b.dead && d.a.dead);
    }
    {   // A's game crashed and is back at the boss before the link is: it goes down to B's
        BossDuo d;
        for (int i = 0; i < 10; ++i) d.a.hit(15'000'000, d.now), d.b.hit(6'000'000, d.now), d.run(400);
        d.run(4000);
        d.cut();
        d.a.fights = boss::Fights(77);
        d.a.load(d.now);
        d.a.hit(1'000'000, d.now);
        d.run(2000);
        d.link = true;
        d.a.hit(1'000'000, d.now), d.b.hit(1'000'000, d.now);
        d.run(12000);
        CHECK(d.b.left() < 0.63 && near(d.a.left(), d.b.left(), 0.01));
    }
    {   // a cutscene of ours: nothing lands meanwhile, all of it after
        BossDuo d;
        d.a.hit(1'000'000, d.now), d.b.hit(1'000'000, d.now);
        d.run(4000);
        d.b.fights.on_cutscene(0x1122334455667788, true, d.now);
        const double b = d.b.left();
        for (int i = 0; i < 10; ++i) d.a.hit(10'000'000, d.now), d.run(7000);  // longer than a fight goes quiet
        CHECK(d.b.left() == b && d.b.fights.cutscene(d.now) && d.a.fights.bars(d.now).empty());
        const uint8_t other[12] = {9, 9, 9, 9}, own[12] = {0, 0, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0, 0};
        d.b.fights.on_cutscene(5, false, d.now);
        d.b.fights.on_sequence_deleted(other, d.now);
        CHECK(d.b.fights.cutscene(d.now));
        d.b.fights.on_sequence_deleted(own, d.now);
        CHECK(!d.b.fights.cutscene(d.now));
        d.run(8000);
        CHECK(near(d.b.left(), d.a.left(), 0.01) && d.b.left() < 0.81);
    }
    {   // the cutscene flag never stays on
        boss::Fights f(1);
        f.on_cutscene(0, true, 1000);
        const uint8_t zeros[16] = {};
        f.on_sequence_deleted(zeros, 2000);
        CHECK(f.cutscene(2000) && !f.cutscene(1000 + boss::kCutsceneMs));
        f.on_world_loading();
        CHECK(!f.cutscene(3000));
        f.on_cutscene(8, true, 4000);
        f.on_receipt(77, 1000, 6000);  // on any enemy, but not one still on its way when it began
        CHECK(f.cutscene(6000));
        f.on_receipt(77, 1000, 7000);
        CHECK(!f.cutscene(7000));
        // Its stage's step into it is not its end, the next one is; so is a blow of ours.
        f.on_load(1, 2, 3, 0, "x", 10000);
        for (const bool blow : {false, true}) {
            f.on_cutscene(8, true, 10000);
            f.on_stage_step(8, 10500), f.on_receipt(1, 1000, 10500);
            f.on_stage_step(9, 15000);
            CHECK(f.cutscene(15000));
            blow ? f.on_receipt(1, 1000, 18000) : f.on_stage_step(8, 18000);
            CHECK(!f.cutscene(18000));
        }
    }
    {   // what we tell of a fight, step by step
        boss::Fights f(1);
        uint64_t t = 100000;
        const auto told = [&] {
            const auto m = f.take_message(t += 5000);
            const auto r = m ? boss::decode(*m) : std::nullopt;
            return r && r->size() == 1 ? (*r)[0] : boss::Report{};
        };
        f.on_load(1, 2, 3, 0, "x", t);
        f.on_hp(1, 90'000, 100'000, true, t);
        boss::Report r = told();  // its receipt is not here yet: neither number has the blow
        CHECK(r.dealt == 0 && r.hp == 1 && r.flags == boss::kFighting);
        f.on_hp(1, 80'000, 100'000, true, t), f.on_receipt(1, 10'000, t);
        r = told();
        CHECK(near(r.dealt, 0.1, 1e-6) && near(r.hp, 0.8, 1e-6));
        // At its last bit with a scene: beaten once nothing more comes.
        f.on_hp(1, 1'000, 100'000, true, t);
        f.on_cutscene(5, true, t);
        f.step(true, t);
        CHECK(told().flags == (boss::kFighting | boss::kCutscene));
        f.step(true, t);
        f.on_cutscene(5, false, t);
        f.step(true, t + 9000);
        CHECK(told().flags == boss::kFighting);
        f.step(true, t += 5000);
        CHECK(told().flags == boss::kFallen);
        // It was only a phase; the next one is not beaten by being brought low without a scene.
        f.on_hp(1, 100'000, 100'000, false, t);
        CHECK(told().flags == boss::kFighting);
        f.on_hp(1, 1'000, 100'000, false, t);
        f.step(true, t += 20000);
        CHECK(told().flags == boss::kFighting);
        // We walk away from it, or our player died and its stage takes it: that is no win.
        f.on_removed(1, t, true);
        CHECK(told().flags == boss::kGone);
        for (const bool died : {true, false}) {
            boss::Fights g(2);
            g.on_load(1, 2, 3, 0, "x", t);
            g.on_hp(1, 1'000, 100'000, true, t), g.on_receipt(1, 99'000, t);
            if (died) g.on_own_death();
            g.on_removed(1, t);
            const auto end = boss::decode(*g.take_message(t));
            CHECK(end && end->size() == 1 && (*end)[0].flags == (died ? boss::kGone : boss::kFallen));
        }
    }
    {   // a peer that lies: at worst our boss is at its last bit, and it takes its time
        BossDuo d;
        d.link = false;
        d.b.hit(1'000'000, d.now);
        boss::Report r{BossGame::kStage, BossGame::kBoss, 1, 99, 0, 4000, 0, boss::kFighting, "x"};
        for (int i = 0; i < 200; ++i) {
            r.fight = 1000 + static_cast<uint32_t>(i);
            d.b.fights.on_message({r}, d.now);
            d.run(100);
            if (i == 10) CHECK(d.b.left() > 0.7);
        }
        CHECK(!d.b.dead && d.b.finishing == 0 && d.b.left() < 0.03 && d.b.lowest >= d.b.max / 50 && d.b.notes.size() < 12);
        r.stage = 1;  // of another stage: nothing to us
        BossGame g(5, 100'000'000);
        g.load(d.now);
        g.hit(1'000'000, d.now);
        g.fights.on_message({r}, d.now);
        for (int i = 0; i < 100; ++i) g.run(d.now += 100);
        CHECK(g.left() > 0.98);
    }
    {   // our injections are dropped (a menu, a loading screen), refused, or cut short by its minimum
        BossDuo d;
        d.a.hit(1'000'000, d.now), d.b.hit(1'000'000, d.now);
        d.run(4000);
        const double before = d.b.left();
        d.b.drops = true;
        d.a.hit(25'000'000, d.now);
        d.run(3000);
        CHECK(d.b.left() == before && d.b.asks > 0);
        d.b.drops = false;
        d.run(8000);
        CHECK(near(d.b.left(), 1 - d.a.dealt - d.b.dealt));
        d.b.min = d.b.hp - 15'000'000;  // 2%: the next one is cut short, and no other is tried
        d.b.asks = 0;
        d.a.hit(50'000'000, d.now);
        d.run(20000);
        CHECK(d.b.hp == d.b.min && d.b.asks == 1 && d.b.count("do not come off") == 1);
        d.b.min = 0;
        d.b.hit(1'000'000, d.now);  // it moves again: the rest goes on
        d.run(8000);
        CHECK(near(d.b.left(), 1 - d.a.dealt - d.b.dealt));
        d.b.min = d.b.hp;  // nothing comes off at all: it does not go on trying
        d.b.asks = 0;
        d.a.hit(50'000'000, d.now), d.b.fights.on_struck_us(d.b.key, d.now);
        d.run(30000);
        CHECK(d.b.asks == 2 && near(d.b.report(d.now).dealt, d.b.dealt, 1e-5));  // and none of it was echoed
        boss::Fights f(3);
        f.on_load(1, 2, 3, 0, "x", 11000);
        f.on_receipt(1, 1000, 11000);
        f.on_hp(1, 99'000, 100'000, true, 11000);
        f.on_message({boss::Report{2, 3, 0, 9, 0, 0.5, 0.5, boss::kFighting, "x"}}, 11000);
        CHECK(f.step(true, 12000).size() == 1 && f.step(true, 12300).empty());
        f.order_refused({1, 1});
        CHECK(f.step(true, 12400).size() == 1 && f.step(false, 19000).empty());
    }
    {   // HP lost to us without a receipt (a burn) while our injection is under way is not that injection
        BossDuo d;
        d.a.hit(1'000'000, d.now), d.b.hit(1'000'000, d.now);
        d.run(4000);
        d.b.drops = true;
        d.a.hit(20'000'000, d.now);
        while (d.b.asks == 0) d.run(10);
        d.run(200);
        d.b.lose(2'000'000, d.now);
        d.run(1500);
        d.b.lose(29'600'000, d.now);  // here it is, all 4% of it
        d.b.drops = false;
        d.run(8000);
        CHECK(near(d.b.left(), 1 - d.a.dealt - d.b.dealt - 2.0 / 740));
    }
    for (const bool busy : {false, true}) {  // what the boss heals between two blows does not hold the friend's up
        BossDuo d;
        d.b.hit(1'000'000, d.now);
        d.run(1000);
        for (int i = 0; i < 20; ++i) {
            d.a.hit(5'000'000, d.now);
            if (busy) d.b.hit(1'000'000, d.now);
            d.b.hp += 50'000;
            d.run(400);
        }
        d.run(6000);
        CHECK(near(d.b.left(), 1 - d.a.dealt - d.b.dealt + 1.0 / 740) && (busy || d.b.count("do not come off") == 0));
    }
    {   // the finishing hit: asked again soon if it could not go, and nothing else is taken off meanwhile
        boss::Fights f(3);
        f.on_load(1, 2, 3, 0, "x", 1000);
        f.on_struck_us(1, 1000);
        f.on_hp(1, 2'000, 100'000, false, 1000);
        const uint32_t ours = (*boss::decode(*f.take_message(1000)))[0].fight;
        f.on_message({boss::Report{2, 3, 0, 9, ours, 1, 0, boss::kFallen, "x"}}, 1000);
        const auto finish = f.step(true, 10000);
        CHECK(finish.size() == 1 && finish[0].hp == 0);
        f.order_refused(finish[0]);
        CHECK(f.step(true, 10000 + boss::kHitGapMs - 1).empty() && f.step(true, 10000 + boss::kHitGapMs).size() == 1);
        f.on_hp(1, 100'000, 100'000, false, 10300);  // its next phase
        CHECK(f.step(true, 10249 + boss::kFinishGapMs).empty());
        const auto next = f.step(true, 10250 + boss::kFinishGapMs);
        CHECK(next.size() == 1 && next[0].hp == 5);
    }
    {   // tougher enemies: the friend's damage counts for 1/k
        BossDuo d;
        d.a.fights.set_scale(2), d.b.fights.set_scale(2);
        d.b.fights.on_struck_us(d.b.key, d.now);
        for (int i = 0; i < 20; ++i) d.a.hit(10'000'000, d.now), d.run(500);
        d.run(5000);
        CHECK(near(d.b.left(), 0.8) && near(d.a.left(), 0.6));
        d.b.fights.on_removed(d.b.key, d.now);  // the same for one who comes late
        d.b.key = 0xB0200500;
        d.b.load(d.now);
        d.b.fights.on_struck_us(d.b.key, d.now);
        d.run(10000);
        CHECK(near(d.b.left(), 0.8));
    }
    {   // whose boss is whose
        boss::Fights f(1);
        const auto theirs = [](uint32_t stage, uint32_t variant, uint8_t flags) {
            return std::vector<boss::Report>{{stage, variant, 1, 7, 0, 0.1, 0.9, flags, "Boss"}};
        };
        f.on_load(1, 100, 5, 1, "Boss", 1000);
        CHECK(f.own_here(5, 1000) && !f.own_here(6, 1000) && f.fight_until() <= 1000);
        // Theirs is in another stage: ours just stands there, a copy of theirs is welcome.
        f.on_message(theirs(200, 5, boss::kFighting), 1000);
        CHECK(!f.own_here(5, 1000) && f.bars(1000).size() == 1);
        // Theirs is another phase's of our stage: no copy next to ours.
        f.on_message(theirs(100, 6, boss::kFighting), 1000);
        CHECK(f.own_here(6, 1000) && f.bars(1000).empty());
        f.on_message(theirs(200, 5, boss::kFighting | boss::kCutscene), 1000);
        CHECK(f.bars(1000).size() == 1 && f.bars(1000)[0].cutscene);
        f.on_message(theirs(200, 5, boss::kGone), 1000);
        CHECK(f.bars(1000).empty());
        // Between two phases ours counts as here, and its stage goes on.
        f.on_struck_us(1, 1000);
        f.on_removed(1, 2000);
        f.on_message(theirs(100, 6, boss::kFighting), 2000);
        CHECK(f.own_here(6, 3000) && f.fight_until() > 3000);
        CHECK(!f.own_here(6, 2000 + boss::kBetweenMs) && f.fight_until() <= 2000 + boss::kBetweenMs);
        f.on_message(theirs(200, 5, boss::kFighting), 40000);
        CHECK(f.bars(40000).size() == 1);
        f.on_link_lost();
        CHECK(f.bars(40000).empty());
        // Two alike in one stage are told apart by their spawn.
        boss::Fights g(1);
        g.on_load(1, 100, 5, 1, "Twin", 11000), g.on_load(2, 100, 5, 2, "Twin", 11000);
        g.on_struck_us(1, 11000), g.on_struck_us(2, 11000);
        g.on_hp(1, 100'000, 100'000, false, 11000), g.on_hp(2, 100'000, 100'000, false, 11000);
        g.on_message({boss::Report{100, 5, 2, 7, 0, 0.5, 0.5, boss::kFighting, "Twin"}}, 11000);
        const auto orders = g.step(true, 12000);
        CHECK(orders.size() == 1 && orders[0].key == 2);
        // Ours of the two fell: what the other player does to that one is not for the other of ours, alive or won.
        const auto told = [&](uint32_t sub, uint32_t fight, double dealt, uint8_t flags, uint64_t t) {
            g.on_message({boss::Report{100, 5, sub, fight, 0, dealt, 1 - dealt, flags, "Twin"}}, t);
        };
        g = boss::Fights(1);
        g.on_load(1, 100, 5, 1, "Twin", 11000), g.on_load(2, 100, 5, 2, "Twin", 11000);
        for (const uint32_t key : {1u, 2u}) g.on_struck_us(key, 11000), g.on_hp(key, 100'000, 100'000, false, 11000);
        g.on_dead(1, 11000);
        told(1, 7, 0.5, boss::kFighting, 11000);
        CHECK(g.step(true, 12000).empty());
        told(2, 8, 0.0, boss::kFighting, 12000);
        g.step(true, 13000);
        // We die, and they beat the second: our next try at it is won, not the one at the first.
        g.on_own_death();
        g.on_removed(2, 13000);
        told(2, 8, 0.9, boss::kFallen, 14000);
        g.on_own_up();
        g.on_load(3, 100, 5, 1, "Twin", 15000), g.on_load(4, 100, 5, 2, "Twin", 15000);
        for (const uint32_t key : {3u, 4u}) g.on_struck_us(key, 15000), g.on_hp(key, 100'000, 100'000, false, 15000);
        const auto won = g.step(true, 16000);
        CHECK(won.size() == 1 && won[0].key == 4);
        // Or not at all: one blow of theirs would come off both.
        for (const bool their_ids_too : {false, true}) {
            boss::Fights h(1);
            h.on_load(1, 100, 5, 1, "Twin", 11000), h.on_load(2, 100, 5, 1, "Twin", 11000);
            h.on_struck_us(1, 11000), h.on_struck_us(2, 11000);
            boss::Report r{100, 5, 1, 7, 0, 0.5, 0.5, boss::kFighting, "Twin"}, s = r;
            s.fight = 8;
            h.on_message(their_ids_too ? std::vector{r, s} : std::vector{r}, 11000);
            CHECK(h.step(true, 12000).empty());
            // Nor is the one left certainly the one they are at.
            h.on_hp(1, 1000, 100'000, false, 12000), h.on_hp(2, 100'000, 100'000, false, 12000);
            their_ids_too ? h.on_dead(1, 12000) : h.on_removed(1, 12000);
            h.on_message({s}, 12000);
            CHECK(h.step(true, 13000).empty());
        }
        // Theirs are two, we have met one.
        for (const uint32_t other : {1u, 2u}) {
            boss::Fights h(1);
            h.on_load(1, 100, 5, 1, "Twin", 11000);
            h.on_struck_us(1, 11000), h.on_hp(1, 100'000, 100'000, false, 11000);
            boss::Report r{100, 5, 1, 7, 0, 0.01, 0.99, boss::kFighting, "Twin"}, s = r;
            s.fight = 8, s.sub = other, s.dealt = 0.5;
            h.on_message({r, s}, 11000);
            const auto of_one = h.step(true, 12000);
            CHECK(other == 1 ? of_one.empty() : of_one.size() == 1 && of_one[0].hp == 1);
        }
        // One of them was only the last phase's actor, taken away a moment later.
        boss::Fights p(1);
        p.on_load(1, 100, 5, 1, "Boss", 11000), p.on_load(2, 100, 5, 1, "Boss", 11000);
        p.on_struck_us(2, 11000), p.on_hp(2, 100'000, 100'000, false, 11000);
        const boss::Report r{100, 5, 1, 7, 0, 0.5, 0.5, boss::kFighting, "Boss"};
        p.on_message({r}, 11000);
        CHECK(p.step(true, 12000).empty());
        p.on_removed(1, 12000);
        p.on_message({r}, 12000);
        CHECK(p.step(true, 13000).size() == 1);
    }
    {   // One of no stage that can be read, as every boss on 4090: the host's copy waits while ours is there, and quest
        // steps while blows go. Nothing about it is told.
        boss::Fights f(1);
        f.on_kept(7, 60010);
        CHECK(f.own_here(60010, 1000) && !f.own_here(60011, 1000) && f.fight_until() == 0);
        f.on_receipt(8, 500, 1000);
        CHECK(f.fight_until() == 0);
        f.on_struck_us(7, 2000);
        CHECK(f.fight_until() == 2000 + boss::kFightMs && !f.take_message(3000));
        f.on_receipt(7, 500, 5000);
        CHECK(f.fight_until() == 5000 + boss::kFightMs && f.take_notes().size() == 1);
        f.on_removed(7, 6000);
        CHECK(!f.own_here(60010, 6000));
        LoadSpec s;
        s.origin = 'Q', s.b4090 = true;
        CHECK(!boss::stage_of(make_load(s)));
    }
    {   // 4090: the stage is searched for in the load, and believed once our game has started a sequence of that name.
        LoadSpec s;
        s.origin = 'Q', s.b4090 = true;
        const auto found = boss::found_stage(make_load(s));
        CHECK(found && found->hash == 0x343A74A6 && found->id == 5);
        for (const char other : {'S', 'F', '-', '?'}) {
            s.origin = other;
            CHECK(!boss::found_stage(make_load(s)));
        }
        boss::Fights a(1), b(2);
        const auto meet = [&](boss::Fights& f) {
            f.on_found(7, 0x343A74A6, 60010, 5, "Ludvig", 1000);
            f.on_kept(7, 60010);
        };
        meet(a);
        a.on_sequence(0x11111111, 1000);  // another one: not ours
        a.on_struck_us(7, 2000);
        CHECK(!a.take_message(2000) && a.own_here(60010, 2000));
        a.on_sequence(0x343A74A6, 3000);
        CHECK(a.own_here(60010, 3000));
        a.on_hp(7, 9000000, 10000000, true, 4000);
        a.on_receipt(7, 1000000, 4000);
        const auto sent = a.take_message(5000);
        CHECK(sent && boss::decode(*sent) && boss::decode(*sent)->at(0).dealt > 0.09);
        if (!sent || !boss::decode(*sent)) return;
        b.on_sequence(0x343A74A6, 500);  // the sequence first works too
        meet(b);
        b.on_message(*boss::decode(*sent), 5000);
        CHECK(b.step(true, 5000).empty());  // nothing comes off before our own player and it have met
        b.on_struck_us(7, 6000);
        b.on_message(*boss::decode(*sent), 6000);
        const auto orders = b.step(true, 9000);
        CHECK(orders.size() == 1 && orders[0].key == 7 && orders[0].hp == 1);  // 1 HP first: its maximum is not told yet
        boss::Fights gone(3);  // removed before its sequence started: never shared, and no longer ours
        meet(gone);
        gone.on_removed(7, 1500);
        gone.on_sequence(0x343A74A6, 2000);
        gone.on_struck_us(7, 2500);
        CHECK(!gone.take_message(3000) && !gone.own_here(60010, 3000));
    }
    {   // the stage in a load
        LoadSpec s;
        s.origin = 'Q';
        const auto from = [&](uint32_t id) {
            auto load = make_load(s);
            const auto t0 = enemy_load::t0_offset(load);
            CHECK(t0);
            if (t0 && id) std::memcpy(load.data() + *t0 + 1047, &id, 4);
            return boss::stage_of(load);
        };
        CHECK(from(0) && from(0)->hash == 0x343A74A6 && from(0)->id == 0x20000005);
        CHECK(from(17) && from(17)->hash == 0x343A74A6 && from(17)->id == 17 && !from(0x60000001) && !from(0xFFFFFFFF));
        for (const char other : {'S', 'F', '-', '?'}) {
            s.origin = other;
            CHECK(!boss::stage_of(make_load(s)));
        }
        s.origin = 'Q';
        auto cut = make_load(s);
        cut.resize(600);
        CHECK(!boss::stage_of(cut) && !boss::stage_of({}));
    }
}

// The objects boss::protection walks, in a memory of our own: a byte never written cannot be read.
struct GameMemory {
    static constexpr uint64_t kExe = 0x140000000, kActor = 0x600000, kStatus = 0x900000, kBuffs = 0xA00000,
                              kEntry = 0xB00000, kState = 0xD00000, kMarks = 0xD10000, kEvent = 0xE30000,
                              kRecordSlot = 0xF10000 + 3 * 0x30 + 0x20, kData = 0xF50000;
    static constexpr uint32_t kKey = 0xB0100500, kId = 0x500;
    std::map<uint64_t, uint8_t> bytes;
    template <class T>
    void put(uint64_t at, T v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        for (size_t i = 0; i < sizeof v; ++i) bytes[at + i] = p[i];
    }
    const char* ask(uint32_t key = kKey) const {
        const auto read = [this](uintptr_t at, void* out, size_t n) {
            for (size_t i = 0; i < n; ++i) {
                const auto b = bytes.find(at + i);
                if (b == bytes.end()) return false;
                static_cast<uint8_t*>(out)[i] = b->second;
            }
            return true;
        };
        return boss::protection(read, kExe, key);
    }
    bool says(const char* what, uint32_t key = kKey) const {
        const char* why = ask(key);
        return why && std::string(why).find(what) != std::string::npos;
    }
    GameMemory() {  // a boss with one buff that is no immunity, playing an action with one event of no weight
        const uint64_t world = 0x100000, manager = 0x200000, bucket = 0x300000, nodes = 0x400000, node = 0x500000,
                       info = 0x700000, parts = 0x800000, control = 0xC00000, layer = 0xE00000, play = 0xE10000,
                       action = 0xE20000, table = 0xF00000, levels = 0xF30000, data = 0xF40000;
        put(kExe + 0x70AAAC8, world), put(world + 0x50, manager), put(manager, kExe + 0x60E2B08);
        put<uint32_t>(manager + 0x98, 4), put(manager + 0xA8, bucket), put(manager + 0xB0, nodes);
        put<uint32_t>(bucket, 1), put(bucket + 8, kId), put<uint32_t>(bucket + 0xC, 2), put(nodes + 16, node);
        put(node + 4, kId), put(node + 8, kActor), put(kActor + 0x60, kKey);
        put(kActor + 0x88, info), put<uint8_t>(info + 1, 4), put(kActor + 0x68, parts);
        put(parts + 0x20, kStatus), put<uint8_t>(kStatus + 0x293, 0), put<uint8_t>(kStatus + 0x296, 0);
        put(parts + 0xF0, kBuffs), put(kBuffs + 0x80, kEntry), put<uint32_t>(kBuffs + 0x88, 1);
        put<uint16_t>(kEntry + 0xEA, 0xFFFF), put<uint16_t>(kEntry + 0xE8, 3), put<uint32_t>(kEntry + 0x134, 0);
        put<int32_t>(kEntry + 0x144, 1), put(kExe + 0x70AB1C8, table), put<uint32_t>(table + 0x20, 8);
        put<uint64_t>(table + 0x18, 0xF10000), put<uint64_t>(kRecordSlot, 0xF20000);
        put<int32_t>(0xF20000 + 0x20, 1), put(0xF20000 + 0x30, levels), put(levels, data), put(data, kData);
        put<uint8_t>(kData + 8, 0x24), put<uint8_t>(kData + 0x98, 2);
        put(parts + 0x40, control), put(control + 0x48, kState), put(kState, kActor);
        put(kState + 0x1A8, kMarks), put<uint32_t>(kState + 0x1B0, 0);
        put(control + 0x88, layer), put<uint64_t>(control + 0x90, 0), put(layer + 0x18, play);
        put(play + 0x28, action), put(play + 0x38, kEvent), put<uint16_t>(action + 0x84, 0);
        put<uint8_t>(action + 0x86, 1), put<uint32_t>(kEvent + 8, 0), put<uint8_t>(kEvent + 0x16, 0);
    }
};

void test_boss_guard() {
    const GameMemory open;
    CHECK(!open.ask());
    CHECK(open.says("cannot be read", GameMemory::kKey + 0x100000));  // same low bits, another actor
    CHECK(GameMemory{}.ask(123) && std::string(GameMemory{}.ask(123)) == "its state cannot be read");

    auto m = open;
    m.put<uint8_t>(GameMemory::kStatus + 0x293, 1);
    CHECK(m.says("dead"));
    m = open, m.put<uint8_t>(GameMemory::kStatus + 0x296, 1);
    CHECK(m.says("targeted"));

    m = open, m.put<uint8_t>(GameMemory::kData + 0x98, 4);
    CHECK(m.says("immune (a buff)"));
    m.put<uint32_t>(GameMemory::kBuffs + 0x88, 0);  // no buff left
    CHECK(!m.ask());
    m = open, m.put<uint64_t>(GameMemory::kRecordSlot, 0);  // its table record is not loaded
    CHECK(m.says("cannot be read"));
    m = open, m.put<int32_t>(GameMemory::kEntry + 0x144, 2);  // a level it does not have
    CHECK(m.says("cannot be read"));
    m = open, m.put<uint32_t>(GameMemory::kBuffs + 0x88, 100000);
    CHECK(m.says("cannot be read"));
    // The same buff named by a skill instead.
    m = open, m.put<uint16_t>(GameMemory::kEntry + 0xEA, 3), m.put<uint64_t>(GameMemory::kExe + 0x70B3E38, 0xF00000);
    m.put<uint64_t>(0xF20000 + 0x20, 0x1100000), m.put<uint64_t>(0x1100000 + 8, GameMemory::kData);
    CHECK(!m.ask());
    m.put<uint8_t>(GameMemory::kData + 0x98, 4);
    CHECK(m.says("immune (a buff)"));

    m = open, m.put<uint32_t>(GameMemory::kState + 0x1B0, 1), m.put<uint8_t>(GameMemory::kMarks + 4, 2);
    CHECK(!m.ask());
    m.put<uint8_t>(GameMemory::kMarks + 4, 3);
    CHECK(m.says("mark"));
    m = open, m.put<uint32_t>(GameMemory::kEvent + 8, 1), m.put<uint8_t>(GameMemory::kEvent + 0x16, 2);
    CHECK(!m.ask());
    m.put<uint8_t>(GameMemory::kEvent + 0x16, 3);
    CHECK(m.says("its action"));
    m.put<uint8_t>(0x700001, 7);  // a kind of actor whose actions the game does not ask
    CHECK(!m.ask());
    m.put<uint8_t>(0x700001, 4), m.put<uint32_t>(GameMemory::kEvent + 8, 2);
    CHECK(!m.ask());

    m = open, m.bytes.erase(GameMemory::kStatus + 0x293);  // any part unreadable: not open
    CHECK(m.says("cannot be read"));
    m = open, m.bytes.erase(GameMemory::kEvent + 0x16), m.put<uint32_t>(GameMemory::kEvent + 8, 1);
    CHECK(m.says("cannot be read"));
}
