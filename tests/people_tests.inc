// The townsfolk near the two players are the host's (people.h, suppress_people=1).
void test_people() {
    namespace et = enemy_twin;
    const auto spawn = [](const LoadSpec& s) { return *people::spawn_of(make_load(s)); };
    const auto at = [](LoadSpec s, float x) { return s.pos.x = x, s; };
    LoadSpec villager;  // no faction, by a schedule of a town that is in none of the tables
    villager.faction = 0, villager.variant = 20431, villager.origin_id = 0x12345678;

    {   // Who is a townsperson: no hostile one, and nobody whose hiding could take something else with it.
        const auto is = [](const LoadSpec& s) { return people::spawn_of(make_load(s)).has_value(); };
        LoadSpec s = villager;
        CHECK(is(villager));
        s.faction = 1000006;
        CHECK(is(s) && people::is_civilian(1000006));
        CHECK(!people::is_civilian(1000016) && !people::is_civilian(0xFFFFFFFF) && !is(LoadSpec{}));
        const auto refused = [&](auto change) {
            LoadSpec r = villager;
            change(r);
            return !is(r);
        };
        CHECK(refused([](LoadSpec& r) { r.type = 4; }) && refused([](LoadSpec& r) { r.type = 6; }));
        CHECK(refused([](LoadSpec& r) { r.owner = 0xA0100001; }) && refused([](LoadSpec& r) { r.variant = 54001; }));
        CHECK(refused([](LoadSpec& r) { r.hierarchy = {0xB0100009}; }));
        CHECK(!people::spawn_of({}) && !people::alone({}));
        LoadSpec member = villager, leader = villager;
        member.parent = 0xB0100009, leader.children = {0xB0100009};
        CHECK(people::alone(make_load(villager)) && !people::alone(make_load(member)) &&
              !people::alone(make_load(leader)));
    }
    {   // A townsman's day is no quest's stage; a scene is.
        CHECK(!spawn(villager).stage);
        // An enemy's reading of the same day is a stage's, so the relay asks the townsperson's (zone_tick).
        CHECK(enemy_load::from_quest_stage(make_load(villager)));
        LoadSpec s = villager;
        s.origin = 'Q';
        CHECK(spawn(s).stage);
    }
    {   // The host's list over the wire, and nothing else goes in.
        people::List l;
        l.complete = true, l.apart = {spawn(villager), spawn(at(villager, 7))};
        const auto b = people::encode(l);
        const auto back = people::decode(b);
        CHECK(b.size() == people::kListHead + 2 * people::kListEntry && back && back->complete &&
              back->apart.size() == 2 && back->apart[1].place.x == 7 && back->apart[1].identity == l.apart[1].identity);
        CHECK(people::decode(people::encode({})));
        for (size_t n = 0; n < b.size(); ++n) CHECK(!people::decode(std::span(b).first(n)));
        auto bad = b;
        bad.push_back(0);
        CHECK(!people::decode(bad));
        bad = b, bad[0] = 2;
        CHECK(!people::decode(bad));
        bad = b, bad[people::kListHead + 7] = 0;  // no kind of origin
        CHECK(!people::decode(bad));
        bad = b;
        const float nan = std::numeric_limits<float>::quiet_NaN();
        std::memcpy(bad.data() + people::kListHead + 16, &nan, 4);
        CHECK(!people::decode(bad));
        CHECK(!people::decode(std::vector<uint8_t>(people::kListHead, 0xFF)));
        l.apart.assign(people::kMaxApart + 5, spawn(villager));
        const auto most = people::decode(people::encode(l));
        CHECK(most && most->apart.size() == people::kMaxApart && !most->complete);  // cut: not the whole truth
    }
    {   // Somebody only the guest has: gone soon beside a copy that stands, late without one (the camp of 31 Dec).
        CHECK(!people::left_over_goes(4999, 3) && people::left_over_goes(5000, 3));
        CHECK(!people::left_over_goes(19000, 21) && !people::left_over_goes(44999, 1e9f));
        CHECK(people::left_over_goes(45000, 1e9f));
    }
    {   // Why a person is never sent, for the logs; nothing to say about one who is, or about an enemy.
        const auto why = [](const LoadSpec& s) { return people::why_not(make_load(s)); };
        LoadSpec member = villager, newer = villager, enemy = villager;
        member.parent = 0xB0100009, newer.faction = 1000300, enemy.faction = 1000016;
        CHECK(!why(villager) && !why(enemy) && why(newer));
        CHECK(why(member) && std::string(why(member)) == "one of a group");
    }
    const uint32_t c1 = 0xB01F0001, c2 = 0xB01F0002, k1 = 0xB0100001, k2 = 0xB0100002;
    {   // One that walked 90 m on in our world: the same person, while each world has one like it.
        people::Book b;
        b.told(c1, spawn(villager).identity), b.loaded(c1, spawn(at(villager, 0)));
        b.match({{k1, spawn(at(villager, 90))}, {k2, spawn(at(villager, 95))}});
        CHECK(!b.stands_for(k1) && !b.stands_for(k2));  // two
        b.match({{k1, spawn(at(villager, 90))}});
        CHECK(b.ours_of(c1) == k1 && b.stands_for(k1) == c1);
    }
    {   // Two copies like one of ours: only who is near is known.
        people::Book b;
        for (uint32_t c : {c1, c2}) b.told(c, spawn(villager).identity);
        b.loaded(c1, spawn(at(villager, 0))), b.loaded(c2, spawn(at(villager, 30)));
        b.match({{k1, spawn(at(villager, 300))}});
        CHECK(!b.stands_for(k1));
        b.match({{k1, spawn(at(villager, 31))}});
        CHECK(b.stands_for(k1) == c2);
    }
    {   // A copy still to stand: ours is not left over, and not hidden either.
        people::Book b;
        b.told(c1, spawn(villager).identity), b.coming(c1, spawn(at(villager, 0)));
        CHECK(b.expects(spawn(at(villager, 200))) && !b.hides(k1, 0) && b.standing().empty());
        b.loaded(c1, spawn(at(villager, 0)));
        CHECK(!b.expects(spawn(at(villager, 200))) && b.standing() == std::vector<uint32_t>{c1});
        b.gone(c1, false);  // we removed it ourselves, or it failed: ours stays
        CHECK(b.expects(spawn(at(villager, 200))) && b.standing().empty());
        b.gone(c1, true);
        CHECK(!b.expects(spawn(at(villager, 200))));
    }
    {   // Who died is dead for both while they are together; a quest's own and everybody after that come back.
        for (const bool stage : {false, true}) {
            LoadSpec who = villager;
            if (stage) who.origin = 'Q';
            people::Book b;
            b.together(true);
            b.told(c1, spawn(who).identity), b.loaded(c1, spawn(who)), b.match({{k1, spawn(who)}});
            CHECK(b.ours_of(c1) == k1);
            b.died(c1, 1000), b.gone(c1, true), b.expire(600000);
            CHECK(b.hides(k1, 600000) == !stage && b.dead(c1) == !stage);
            b.together(false);
            CHECK(!b.hides(k1, 600000));
        }
    }
    {   // A long evening: the dead make room for the living, the first to die first.
        people::Book b;
        b.together(true);
        for (uint32_t i = 1; i <= et::TwinBook::kMaxCopies + 10; ++i) {
            const uint32_t c = 0xB01F0000u + i;
            b.told(c, spawn(villager).identity), b.loaded(c, spawn(villager)), b.died(c, i);
        }
        CHECK(!b.dead(c1) && b.dead(0xB01F0000u + et::TwinBook::kMaxCopies + 10));
        b.told(0xB01FE000, spawn(villager).identity), b.loaded(0xB01FE000, spawn(villager));
        CHECK(b.standing() == std::vector<uint32_t>{0xB01FE000});
    }
    {   // That the game protects somebody is never overruled by the cheat kill: a townsman's day is a schedule.
        CHECK(!hit_batch::may_cheat(enemy_load::origin(make_load(villager)), true, true));
    }
}
