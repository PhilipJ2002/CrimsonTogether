// Riders and tower archers both worlds have (common/pair_state.h).

// One of the two games: its book, and a server that takes off an enemy what it is told to and says so
// a moment later, as the real one does.
struct PairGame {
    struct Foe {
        int64_t hp = 0, max = 0;  // x1000
        bool dead = false;
    };
    pairs::Book book;
    std::map<uint32_t, Foe> foes;
    pairs::Book::Near where{true, true};
    bool says_us = false;       // the server names our player for what we ask it, too
    bool can_finish = true, finish_kills = true;
    bool deaf = false;          // what we ask for never reaches the server
    int finishes = 0, asked = 0;
    std::vector<std::string> log;
    std::vector<std::function<void()>> later;

    void spawn(uint32_t key, uint64_t identity, int64_t hp = 100'000) {
        foes[key] = {hp, hp};
        book.on_load(key, {identity, nullptr, "a rider"});
    }
    void lose(uint32_t key, int64_t x1000, bool by_us) {
        Foe& f = foes.at(key);
        if (f.dead) return;
        f.hp = std::max<int64_t>(0, f.hp - x1000);
        book.on_hp(key, f.hp, f.max, by_us);
    }
    void hit(uint32_t key, int64_t x1000) {  // a blow of our player
        lose(key, x1000, true);
        if (foes.at(key).hp > 0) return;
        foes.at(key).dead = true;
        book.on_dead(key);
    }

    // What the book needs of the game.
    pairs::Book::Near near_of(uint32_t) const { return where; }
    bool hurt(uint32_t key, int64_t x1000) {
        ++asked;
        if (!deaf) later.push_back([this, key, x1000] { lose(key, x1000, says_us); });
        return true;
    }
    bool finish(uint32_t key) {
        if (!can_finish || foes.at(key).hp <= 0) return false;
        ++finishes;
        if (finish_kills) later.push_back([this, key] { hit(key, foes.at(key).hp); });
        return true;
    }
    void tell(const std::string&, const std::string& text) { log.push_back(text); }

    int said(const char* text) const {
        return static_cast<int>(std::count_if(log.begin(), log.end(),
                                              [&](const auto& l) { return l.find(text) != std::string::npos; }));
    }
    std::optional<std::vector<uint8_t>> step(uint32_t now, bool ready = true) {
        book.step(now, ready, *this);
        if (ready) for (auto& f : std::exchange(later, {})) f();  // else the server stands still too
        return book.report();
    }
};

// Both games run for a second, and their messages arrive.
void play_pairs(PairGame& a, PairGame& b, uint32_t& now, int steps = 10) {
    for (int i = 0; i < steps; ++i, now += pairs::kStepMs) {
        if (const auto m = a.step(now)) CHECK(b.book.on_message(*m));
        if (const auto m = b.step(now)) CHECK(a.book.on_message(*m));
    }
}

void test_pair_ledger() {
    // What either takes off counts on both, once, and never comes back: also if the server named our
    // player for the damage we ask it to do.
    for (bool says_us : {false, true}) {
        PairGame a, b;
        uint32_t now = 1000;
        a.says_us = b.says_us = says_us;
        a.spawn(1, 7);
        b.spawn(2, 7);
        play_pairs(a, b, now);
        CHECK(a.said("paired") == 1 && b.said("paired") == 1);
        a.hit(1, 30'000);
        play_pairs(a, b, now);
        CHECK(a.foes[1].hp == 70'000 && b.foes[2].hp == 70'000);
        b.hit(2, 20'500);
        a.hit(1, 10'000);  // both at once
        play_pairs(a, b, now, 50);
        CHECK(a.foes[1].hp == 39'500 && b.foes[2].hp == 39'500);
        CHECK(a.said("first shared damage") == 1 && b.said("first shared damage") == 1);
        // The last HP is never taken, only by the finishing hit once the other one fell.
        a.hit(1, 39'000);
        play_pairs(a, b, now);
        CHECK(b.foes[2].hp == 1'000 && !b.foes[2].dead && b.finishes == 0);
        a.hit(1, 500);
        play_pairs(a, b, now);
        CHECK(a.foes[1].dead && b.foes[2].dead && b.finishes == 1 && a.finishes == 0);
        CHECK(b.said("finished") == 1);
    }
    {   // a kill in one blow: ours never said its HP yet
        PairGame a, b;
        uint32_t now = 1000;
        a.spawn(1, 7);
        b.spawn(2, 7);
        play_pairs(a, b, now);
        a.hit(1, 100'000);
        play_pairs(a, b, now);
        CHECK(b.foes[2].dead && b.finishes == 1);
    }
    {   // not while one of us is down or our game stands still; then it catches up
        PairGame a, b;
        uint32_t now = 1000;
        a.spawn(1, 7);
        b.spawn(2, 7);
        play_pairs(a, b, now);
        a.hit(1, 30'000);
        const auto m = a.step(now);
        CHECK(m && b.book.on_message(*m));
        for (int i = 0; i < 10; ++i, now += pairs::kStepMs) b.step(now, false);
        CHECK(b.foes[2].hp == 100'000);
        a.hit(1, 70'000);
        play_pairs(a, b, now);
        CHECK(b.foes[2].dead && b.finishes == 1);
    }
    {   // nor is anything taken twice when our game stands still with a request under way; and what the
        // other player did meanwhile counts, also if it began before we were seen as a pair
        PairGame a, b;
        uint32_t now = 1000;
        a.spawn(1, 7);
        b.spawn(2, 7);
        play_pairs(a, b, now);
        a.hit(1, 30'000);
        const auto m = a.step(now);
        CHECK(m && b.book.on_message(*m));
        b.book.step(now, true, b);
        CHECK(b.asked == 1 && b.foes[2].hp == 100'000);
        for (int i = 0; i < 100; ++i, now += pairs::kStepMs) b.step(now, false);
        b.book.step(now, true, b);
        play_pairs(a, b, now);
        CHECK(b.asked == 2 && b.foes[2].hp == 70'000);  // 1 HP to learn how much it has, then the rest

        PairGame c, d;
        c.spawn(1, 7);
        d.spawn(2, 7);
        const auto alive = c.step(now);
        CHECK(alive && d.book.on_message(*alive));
        d.step(now, false);
        c.hit(1, 100'000);
        const auto dead = c.step(now += pairs::kStepMs);
        CHECK(dead && d.book.on_message(*dead));
        d.step(now, false);
        CHECK(!d.foes[2].dead);
        play_pairs(c, d, now);
        CHECK(d.foes[2].dead && d.finishes == 1);
    }
    {   // a blow of ours as big as theirs, just when theirs lands: both count
        PairGame a, b;
        uint32_t now = 1000;
        a.spawn(1, 7);
        b.spawn(2, 7);
        play_pairs(a, b, now);
        a.hit(1, 10'000);
        play_pairs(a, b, now);
        a.hit(1, 28'000);
        const auto m = a.step(now);
        CHECK(m && b.book.on_message(*m));
        b.book.step(now, true, b);
        b.hit(2, 28'000);
        for (auto& f : std::exchange(b.later, {})) f();
        play_pairs(a, b, now);
        CHECK(a.foes[1].hp == 34'000 && b.foes[2].hp == 34'000);
    }
    {   // a blow of ours just before theirs lands leaves it standing at 0 HP: it falls with theirs all the same
        PairGame a, b;
        uint32_t now = 1000;
        a.spawn(1, 7);
        b.spawn(2, 7, 60'000);
        play_pairs(a, b, now);
        b.hit(2, 1'000);
        play_pairs(a, b, now);
        a.hit(1, 50'000);
        const auto m = a.step(now);
        CHECK(m && b.book.on_message(*m));
        b.book.step(now, true, b);
        b.hit(2, 20'000);
        for (auto& f : std::exchange(b.later, {})) f();
        CHECK(b.foes[2].hp == 0 && !b.foes[2].dead);
        a.hit(1, 100'000);
        play_pairs(a, b, now, 50);
        CHECK(a.foes[1].dead && b.foes[2].dead && b.finishes == 1);
        // One that a blow did kill gets nothing back in the instant before its death is known.
        PairGame c, d;
        c.spawn(1, 7);
        d.spawn(2, 7);
        play_pairs(c, d, now);
        d.can_finish = false;
        c.hit(1, 100'000);
        play_pairs(c, d, now);
        const int asked = d.asked;
        d.lose(2, 100'000, true);
        d.step(now += pairs::kStepMs);
        d.book.on_dead(2);
        d.step(now += pairs::kStepMs);
        CHECK(d.asked == asked);
    }
    {   // a request that never got there is made again, and not before it is surely lost
        PairGame a, b;
        uint32_t now = 1000;
        a.spawn(1, 7);
        b.spawn(2, 7);
        play_pairs(a, b, now);
        b.deaf = true;
        a.hit(1, 30'000);
        play_pairs(a, b, now, 5);
        a.hit(1, 70'000);  // no finishing hit on top of it either
        play_pairs(a, b, now, 20);
        CHECK(b.asked == 1 && b.finishes == 0);
        b.deaf = false;
        play_pairs(a, b, now, pairs::kAnswerMs / pairs::kStepMs);
        CHECK(b.asked == 2 && b.foes[2].dead);
    }
    {   // the finishing hit does not kill: some more, then it is left alone
        PairGame a, b;
        uint32_t now = 1000;
        a.spawn(1, 7);
        b.spawn(2, 7);
        play_pairs(a, b, now);
        b.finish_kills = false;
        a.hit(1, 100'000);
        play_pairs(a, b, now);
        CHECK(b.finishes == 1);
        play_pairs(a, b, now, 400);
        CHECK(b.finishes == pairs::kFinishTries && b.said("still alive") == 1 && !b.foes[2].dead);
    }
}

void test_pair_messages() {
    using namespace pairs;
    const std::vector<Entry> list = {{7, 1, 0, false}, {0xFFFF'0000'1234'5678ull, 0xFFFFFFFF, kMaxDealt, true}};
    const auto good = encode(list);
    const auto back = decode(good);
    CHECK(good.size() == 1 + 2 * kEntryBytes && back && back->size() == 2);
    CHECK(back && back->at(7) == list[0] && back->at(list[1].identity) == list[1]);
    CHECK(decode(encode({})) && decode(encode({}))->empty());
    // Garbage: refused whole.
    auto bad = [&](std::vector<Entry> l) { return !decode(encode(l)); };
    CHECK(bad({{0, 1, 0, false}}) && bad({{7, 0, 0, false}}));
    CHECK(bad({{7, 1, -1, false}}) && bad({{7, 1, kMaxDealt + 1, false}}));
    CHECK(bad({{7, 1, 0, false}, {7, 2, 0, true}}));  // the same one twice
    CHECK(bad(std::vector<Entry>(kMaxEntries + 1, Entry{7, 1, 0, false})));
    CHECK(!decode({}) && !decode({1}) && !decode({0, 0}));
    for (size_t n = 0; n < good.size(); ++n) CHECK(!decode({good.begin(), good.begin() + static_cast<ptrdiff_t>(n)}));
    auto odd = good;
    odd.back() = 2;  // neither alive nor dead
    CHECK(!decode(odd));
    odd = good;
    odd.push_back(0);
    CHECK(!decode(odd));

    // Repeated, late and garbled messages change nothing.
    PairGame a, b;
    uint32_t now = 1000;
    a.spawn(1, 7);
    b.spawn(2, 7);
    play_pairs(a, b, now);
    std::vector<std::vector<uint8_t>> sent;
    for (int i = 0; i < 5; ++i, now += kStepMs) {
        a.hit(1, 10'000);
        if (const auto m = a.step(now)) sent.push_back(*m);
        CHECK(b.book.on_message(sent.back()));
        b.step(now);
    }
    b.step(now += kStepMs);
    CHECK(sent.size() == 5 && b.foes[2].hp == 50'000);
    for (size_t i : {4u, 0u, 3u, 3u, 1u, 4u, 2u, 0u, 4u}) {
        CHECK(b.book.on_message(sent[i]));
        CHECK(!b.book.on_message({9, 9, 9}));
        for (int k = 0; k < 3; ++k) b.step(now += kStepMs);
        CHECK(b.foes[2].hp == 50'000);
    }
    CHECK(b.said("paired") == 1);
}

void test_pair_rules() {
    using pairs::kStepMs;
    {   // the link is lost for a while: nothing is taken twice, and what happened meanwhile comes off then
        PairGame a, b;
        uint32_t now = 1000;
        a.spawn(1, 7), a.spawn(3, 8);
        b.spawn(2, 7), b.spawn(4, 8);
        play_pairs(a, b, now);
        a.hit(1, 10'000);
        play_pairs(a, b, now);
        CHECK(b.foes[2].hp == 90'000);
        a.book.forget_partner();
        b.book.forget_partner();
        a.hit(1, 20'000);
        a.hit(3, 100'000);  // killed while the link was down
        for (int i = 0; i < 20; ++i, now += kStepMs) a.step(now), b.step(now);
        a.book.forget_partner();  // told to nobody: again after the link is back
        CHECK(b.foes[2].hp == 90'000 && !b.foes[4].dead);
        play_pairs(a, b, now);
        CHECK(a.foes[1].hp == 70'000 && b.foes[2].hp == 70'000 && b.foes[4].dead && b.finishes == 1);
        // Another player, or the same one after starting the game again: what they did so far is not ours.
        PairGame c;
        c.spawn(1, 7);
        c.hit(1, 50'000);
        b.book.forget_partner();
        play_pairs(c, b, now);
        CHECK(b.said("paired") == 3 && b.foes[2].hp == 70'000);
        c.hit(1, 5'000);
        play_pairs(c, b, now);
        CHECK(b.foes[2].hp == 65'000);
        PairGame d;
        d.spawn(1, 7);
        d.step(now);
        d.hit(1, 100'000);
        b.book.forget_partner();
        play_pairs(d, b, now, 150);  // why there is no pair is told once in 10 s
        CHECK(!b.foes[2].dead && b.finishes == 1 && b.said("theirs had already fallen") == 1);
    }
    {   // theirs had fallen before the other player came: ours is ours alone
        PairGame a, b;
        uint32_t now = 1000;
        a.spawn(1, 7);
        b.spawn(2, 7);
        b.where.them = false;
        a.hit(1, 50'000);
        play_pairs(a, b, now);
        CHECK(b.said("paired") == 0 && b.said("the other player is not near it") == 1);
        a.hit(1, 50'000);
        play_pairs(a, b, now);
        b.where.them = true;
        play_pairs(a, b, now, 200);
        CHECK(b.foes[2].hp == 100'000 && b.finishes == 0 && b.said("theirs had already fallen") == 1);
        // An unloaded one did not fall.
        PairGame c, d;
        c.spawn(1, 7);
        d.spawn(2, 7);
        play_pairs(c, d, now);
        c.book.on_removed(1);
        play_pairs(c, d, now);
        CHECK(!d.foes[2].dead && d.finishes == 0);
        // One that fell and was cleared away is still told...
        c.spawn(3, 7);
        play_pairs(c, d, now);
        d.can_finish = false;
        c.hit(3, 100'000);
        play_pairs(c, d, now);
        c.book.on_removed(3);
        d.book.forget_partner();
        c.book.forget_partner();
        CHECK(c.step(now) && !c.step(now));
        // ...but not from before the world was loaded again, and what stood there does not stand in the way.
        c.spawn(4, 8);
        c.book.on_world_loading();
        CHECK(c.step(now) == pairs::encode({}));
        c.spawn(5, 8);
        d.spawn(6, 8);
        play_pairs(c, d, now);
        CHECK(d.said("paired") == 3);
    }
    {   // two from the same spot: neither has a pair while both stand, whichever side has them
        PairGame a, b;
        uint32_t now = 1000;
        a.spawn(1, 7), a.spawn(3, 7);
        b.spawn(2, 7);
        play_pairs(a, b, now, 250);
        a.hit(1, 10'000), a.hit(3, 10'000), b.hit(2, 10'000);
        play_pairs(a, b, now);
        CHECK(a.said("paired") == 0 && b.said("paired") == 0);
        CHECK(a.foes[1].hp == 90'000 && a.foes[3].hp == 90'000 && b.foes[2].hp == 90'000);
        CHECK(a.said("two of ours") == 2 && b.said("none from that spot near them, or two") == 1);
        // One falls: nobody knows which it was over there, so the other player's is not finished...
        a.hit(1, 100'000);
        play_pairs(a, b, now);
        CHECK(!b.foes[2].dead && b.finishes == 0);
        // ...and the one left has a pair from here on.
        CHECK(a.said("paired") == 1 && b.said("paired") == 1);
        CHECK(b.foes[2].hp == 90'000);
        a.hit(3, 90'000);
        play_pairs(a, b, now);
        CHECK(b.foes[2].dead);
    }
    {   // a respawn is another one: the old damage and the old death are not its own
        PairGame a, b;
        uint32_t now = 1000;
        a.spawn(1, 7);
        b.spawn(2, 7);
        play_pairs(a, b, now);
        a.hit(1, 60'000);
        play_pairs(a, b, now);
        b.can_finish = false;  // the finish has to wait...
        a.hit(1, 40'000);
        play_pairs(a, b, now);
        CHECK(!b.foes[2].dead);
        a.spawn(11, 7);  // ...and theirs is back meanwhile
        play_pairs(a, b, now);
        b.can_finish = true;
        play_pairs(a, b, now);
        CHECK(!b.foes[2].dead && b.finishes == 0 && a.foes[11].hp == 100'000);
        b.hit(2, 40'000);  // the two that stand are a pair
        play_pairs(a, b, now);
        CHECK(b.foes[2].dead && a.foes[11].dead && a.finishes == 1);
        b.spawn(12, 7);  // only ours is back: theirs is still told as fallen
        play_pairs(a, b, now);
        CHECK(b.foes[12].hp == 100'000 && b.finishes == 0);
        a.spawn(21, 7);
        play_pairs(a, b, now);
        a.hit(21, 10'000);
        play_pairs(a, b, now);
        CHECK(b.foes[12].hp == 90'000);
        play_pairs(a, b, now, 1000);  // the old deaths are forgotten, the pair stays
        CHECK(!a.foes[21].dead && b.foes[12].hp == 90'000);
        // Another comes from that spot the moment one falls: what finishes the other player's does not take
        // it along, whether that hit kills at once or misses.
        for (bool kills : {true, false}) {
            PairGame c, d;
            c.spawn(1, 7);
            d.spawn(2, 7);
            play_pairs(c, d, now);
            d.finish_kills = kills;
            c.hit(1, 100'000);
            const auto m = c.step(now);
            CHECK(m && d.book.on_message(*m));
            d.step(now), d.step(now += kStepMs), d.step(now += kStepMs);
            CHECK(d.finishes == 1 && d.foes[2].dead == kills);
            c.spawn(3, 7);
            play_pairs(c, d, now, 200);
            if (!kills) d.hit(2, 100'000);
            play_pairs(c, d, now, 200);
            CHECK(d.foes[2].dead && c.foes[3].hp == 100'000 && c.finishes == 0);
        }
    }
    {   // a hostile other player: only those near both of us, never the last HP, a few kills at a time
        PairGame a;
        uint32_t now = 1000;
        std::vector<pairs::Entry> list;
        for (uint32_t k = 1; k <= 20; ++k) {
            a.spawn(k, 100 + k);
            list.push_back({100 + k, 1, 0, false});
        }
        list.push_back({7, 1, 0, false});  // not one of ours
        auto say = [&](int steps) {
            CHECK(a.book.on_message(pairs::encode(list)));
            for (int i = 0; i < steps; ++i, now += kStepMs) a.step(now);
        };
        a.where = {true, false};
        say(1);
        for (auto& e : list) e.dead = true;
        say(50);
        CHECK(a.finishes == 0);
        a.where = {true, true};
        for (auto& e : list) e.dead = false, e.dealt = 0, e.life = 2;
        say(3);
        for (auto& e : list) e.dealt = pairs::kMaxDealt;
        say(50);
        for (uint32_t k = 1; k <= 20; ++k) CHECK(a.foes[k].hp == 1'000 && !a.foes[k].dead);
        const int asked = a.asked;
        for (auto& e : list) e.dealt = 0, e.life = 3;
        say(1);
        for (auto& [k, f] : a.foes) f.hp = f.max, a.book.on_hp(k, f.hp, f.max, false);
        for (auto& e : list) e.dealt = pairs::kMaxDealt;
        say(1);
        CHECK(a.asked == asked + pairs::kOrders);  // never enough to fill the queue to our server
        for (auto& e : list) e.dead = true;
        say(10);
        CHECK(a.finishes == static_cast<int>(pairs::kFinishBurst));
        say(100);
        CHECK(a.finishes <= static_cast<int>(pairs::kFinishBurst + 11 * pairs::kFinishPerS));
    }
}

void test_pair_classify() {
    // The mount and the tower were loaded before; anything else is not known.
    const auto type_of = [](uint32_t key) -> uint8_t { return key == 0xB0100300 ? 5 : key == 0xB0100301 ? 7 : 0; };
    const auto of = [&](const LoadSpec& s) { return pairs::classify(make_load(s), type_of); };
    LoadSpec rider;  // a hostile bandit...
    CHECK(!of(rider).identity && !of(rider).refused);  // ...on foot: the relay copies it
    rider.parent = 0xB0100223;                         // a camp member on foot
    CHECK(!of(rider).identity && !of(rider).refused);
    rider.parent = 0xB0100300;
    LoadSpec archer = rider;
    archer.parent = 0xB0100301;
    CHECK(of(rider).identity && of(rider).label.starts_with("rider \"Bleed Bandit\""));
    CHECK(of(archer).identity && of(archer).label.starts_with("archer"));
    // The same spawn in the other world: another key, and often another variant.
    LoadSpec other = rider;
    other.key = 0xB0200777, other.variant = 50009;
    CHECK(of(other).identity == of(rider).identity);
    other.origin_id = 0x58E673FD;
    CHECK(of(other).identity != of(rider).identity);
    // No spawn point: where it stands. A tower elsewhere is another.
    archer.origin = '-';
    other = archer;
    other.key = 0xB0200777, other.variant = 50009;
    CHECK(of(archer).identity && of(other).identity == of(archer).identity);
    other.pos.x += 40.0f;
    CHECK(of(other).identity != of(archer).identity);
    // A camp's node has one slot for many: told apart by where they stand.
    archer.origin = 'F', archer.origin_id = 1000010;
    other = archer;
    other.key = 0xB0200777, other.variant = 50009;
    CHECK(of(archer).identity && of(other).identity == of(archer).identity);
    other.pos.x += 40.0f;
    CHECK(of(other).identity != of(archer).identity);
    // Its riders are up to 20 m off their place by the time each world loads them.
    archer.parent = other.parent = 0xB0100300;
    CHECK(of(archer).identity && of(other).identity == of(archer).identity);
    // Never townsfolk, mercenaries, bosses, quests, animals or anything of the mod's.
    const auto none = [&](auto change) {
        LoadSpec s = rider;
        change(s);
        return !of(s).identity;
    };
    CHECK(none([](LoadSpec& s) { s.faction = 0; }) && none([](LoadSpec& s) { s.faction = 1000001; }));
    CHECK(none([](LoadSpec& s) { s.owner = 0x90100001; }) && none([](LoadSpec& s) { s.variant = 54001; }));
    CHECK(none([](LoadSpec& s) { s.origin_id = 0x12345678; }) && none([](LoadSpec& s) { s.origin = '?'; }));
    CHECK(none([](LoadSpec& s) { s.type = 4; }) && none([](LoadSpec& s) { s.type = 6; }));
    CHECK(none([](LoadSpec& s) { s.key = 0xB01F0001; }) && none([](LoadSpec& s) { s.key = 0xA010F001; }));
    LoadSpec boss = rider;
    boss.variant = 54001;
    CHECK(of(boss).refused);  // said in the log
    CHECK(!pairs::classify(std::vector<uint8_t>(10, 0), type_of).identity);
    // One we may not share is never told nor touched, and the log says why.
    PairGame a;
    a.foes[1] = {100'000, 100'000};
    a.book.on_load(1, of(boss));
    CHECK(a.step(1000) == pairs::encode({}) && a.said("no pair: a boss or unique variant") == 1);
}

void test_pair() {
    test_pair_classify();
    test_pair_messages();
    test_pair_ledger();
    test_pair_rules();
}
