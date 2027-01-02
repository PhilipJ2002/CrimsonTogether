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
    {   // Never another villager: other looks, by the same spawn id or at the very spot of a point with none.
        for (const char origin : {'S', '-'}) {
            LoadSpec who = at(villager, 0);
            who.origin = origin;
            LoadSpec other = who;
            other.variant = who.variant + 1;
            people::Book b;
            b.told(c1, spawn(who).identity), b.loaded(c1, spawn(who));
            b.match({{k1, spawn(other)}});
            CHECK(!b.stands_for(k1));
            b.match({{k1, spawn(other)}, {k2, spawn(at(who, 2))}});
            CHECK(b.ours_of(c1) == k2);
        }
    }
    {   // A town's post (faction node + slot) draws its guard anew in each world: other looks, still the same post.
        LoadSpec who = at(villager, 0);
        who.origin = 'F', who.faction = 1000131, who.origin_id = 1000036;
        LoadSpec ours = at(who, 2);
        ours.variant = who.variant + 1;
        people::Book b;
        b.told(c1, spawn(who).identity), b.loaded(c1, spawn(who));
        b.match({{k1, spawn(ours)}});
        CHECK(b.ours_of(c1) == k1);
    }
    {   // Another like it still to come: which of the two is far off is not known yet.
        people::Book b;
        b.told(c1, spawn(villager).identity), b.loaded(c1, spawn(at(villager, 0)));
        b.told(c2, spawn(villager).identity), b.coming(c2, spawn(at(villager, 200)));
        b.match({{k1, spawn(at(villager, 90))}});
        CHECK(!b.stands_for(k1));
        b.gone(c2, true);
        b.match({{k1, spawn(at(villager, 90))}});
        CHECK(b.stands_for(k1) == c1);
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
    {   // Talking to a copy: only the key changes, where the captured messages of 2 Jan have it.
        const auto hex = [](std::string_view h) {
            std::vector<uint8_t> b;
            for (size_t i = 0; i + 2 <= h.size(); i += 2) {
                b.push_back(static_cast<uint8_t>(std::stoul(std::string(h.substr(i, 2)), nullptr, 16)));
            }
            return b;
        };
        constexpr uint32_t own = 0xA0100001;
        const auto to_copy = [](uint32_t k) { return k == 0xB0100C7C || k == 0xB0100880 ? 0xB01F0001u : 0u; };
        const auto nobody = [](uint32_t) { return 0u; };
        struct Case {
            std::span<const people::TalkKey> table;
            uint16_t op;
            const char *in, *out;
        };
        const Case cases[] = {
            {people::kTalkRequests, 2535, "7C0C10B0", "01001FB0"},
            {people::kTalkRequests, 2877, "010010A07C0C10B0AD00000000000000000000000100000000",
             "010010A001001FB0AD00000000000000000000000100000000"},
            {people::kTalkRequests, 3134, "010010A07C0C10B0AD00000000000000", "010010A001001FB0AD00000000000000"},
            {people::kTalkRequests, 2446, "7C0C10B001", "01001FB001"},
            {people::kTalkAnswers, 2959, "04010010A07C0C10B001000000460C0000", "04010010A001001FB001000000460C0000"},
            {people::kTalkAnswers, 3063, "010010A0010010A07C0C10B0AD00000000000000000000000100000000",
             "010010A0010010A001001FB0AD00000000000000000000000100000000"},
            // A real refusal of a loot (who, whom, interaction, error): the same message refuses a talk.
            {people::kTalkAnswers, 3119, "010010A0800810B049420F0061C6692500000000000100",
             "010010A001001FB049420F0061C6692500000000000100"},
            {people::kTalkAnswers, 2494, "010010A0010010A07C0C10B0AD00000000000000",
             "010010A0010010A001001FB0AD00000000000000"},
            {people::kTalkAnswers, 2767, "010010A07C0C10B001", "010010A001001FB001"},
            {people::kTalkAnswers, 2324, "7C0C10B07C0C10B020000000", "01001FB001001FB020000000"},
            {people::kTalkAnswers, 2291, "04010010A00000000000007C0C10B0D010000001000000",
             "04010010A000000000000001001FB0D010000001000000"},
        };
        for (const Case& c : cases) {
            auto b = hex(c.in);
            CHECK(people::is_talk(c.table, c.op) && people::rename_talk(c.table, c.op, b, own, to_copy) && b == hex(c.out));
            b = hex(c.in);
            CHECK(!people::rename_talk(c.table, c.op, b, own, nobody) && b == hex(c.in));  // not paired
            CHECK(!people::rename_talk(c.table, 2005, b, own, to_copy) && b == hex(c.in));  // not a talk message
            const auto shortest = std::find_if(c.table.begin(), c.table.end(), [&](const auto& t) { return t.op == c.op; });
            b.resize(shortest->size - 1);
            CHECK(!people::rename_talk(c.table, c.op, b, own, to_copy));
        }
        // People of the town do these with each other: never ours to rename.
        const Case theirs[] = {
            {people::kTalkRequests, 2877, "270A10B07C0C10B0B326000000000000000000000100000000", ""},
            {people::kTalkAnswers, 3063, "270A10B0270A10B07C0C10B0B326000000000000000000000100000000", ""},
            {people::kTalkAnswers, 2494, "010010A0270A10B07C0C10B0B326000000000000", ""},
        };
        for (const Case& c : theirs) {
            auto b = hex(c.in);
            CHECK(!people::rename_talk(c.table, c.op, b, own, to_copy) && b == hex(c.in));
            CHECK(!people::rename_talk(c.table, c.op, b, 0, to_copy) && b == hex(c.in));  // who we are is not known
        }
        // Out to our own and back to the copy, by the book that pairs them.
        people::Book book;
        const uint32_t copy = 0xB01F0001, ours = 0xB0100C7C;
        book.told(copy, spawn(villager).identity), book.loaded(copy, spawn(villager));
        book.match({{ours, spawn(villager)}});
        CHECK(book.ours_of(copy) == ours && book.stands_for(ours) == copy);
        auto b = hex("010010A001001FB0AD00000000000000");
        CHECK(people::rename_talk(people::kTalkRequests, 3134, b, own, [&](uint32_t k) { return book.ours_of(k); }) &&
              b == hex("010010A07C0C10B0AD00000000000000"));
        CHECK(people::rename_talk(people::kTalkRequests, 3134, b, own, [&](uint32_t k) { return book.stands_for(k); }) &&
              b == hex("010010A001001FB0AD00000000000000"));
        // The obstacle a conversation sets is lifted on the same one of ours, whatever became of the pair.
        people::Obstacle obstacle;
        CHECK(obstacle.target(copy, false, 0) == 0);  // none set: left as it is
        CHECK(obstacle.target(copy, true, ours) == ours);
        CHECK(obstacle.target(copy + 1, false, 0) == 0);
        CHECK(obstacle.target(copy, false, 0) == ours);  // parted, or the copy died, meanwhile
    }
    {   // The civilians of both PCs in the logs: one line each, and what two worlds could be matched by.
        people::CivilianLog log;
        const auto load = make_load(villager);
        const auto line = log.line(k1, load);
        CHECK(line && line->find("\"Bleed Bandit\" variant 20431 faction 0 origin S 0x12345678/7 at (") !=
                          std::string::npos && line->ends_with(") alone"));
        CHECK(!log.line(k1, load));  // once
        LoadSpec member = villager, enemy = villager;
        member.parent = 0xB0100009, enemy.faction = 1000016;
        const auto grouped = log.line(k2, make_load(member));
        CHECK(grouped && grouped->ends_with("in a group (member)"));
        CHECK(!log.line(0xB0100003, make_load(enemy)) && !log.line(0xB0100004, {}));
        size_t lines = 2;
        for (uint32_t i = 0; i < people::kCivilianLines + 5; ++i) lines += log.line(0xB0100100 + i, load).has_value();
        CHECK(lines == people::kCivilianLines);
    }
    {   // The copy we talk to stays: a greeting for a while, a conversation until it ends.
        people::TalkHold hold;
        const uint32_t a = 0xB01F0001, b = 0xB01F0002;
        CHECK(!hold.holds(a, 0) && !hold.holds(0, 0));
        hold.press(a, 1000);
        CHECK(hold.holds(a, 1000) && !hold.holds(b, 1000) && !hold.holds(a, 1000 + people::kHoldPressMs));
        hold.talk(a, 2000);
        hold.press(a, 3000);  // a second press in a conversation does not cut it short
        CHECK(hold.holds(a, 2000 + people::kHoldTalkMs - 1));
        hold.end(b);
        CHECK(hold.holds(a, 3000));
        hold.end(a);
        CHECK(!hold.holds(a, 3000));
        hold.talk(a, 4000);
        hold.press(b, 5000);  // another one: its own time, not the first one's
        CHECK(!hold.holds(a, 5000) && hold.holds(b, 5000) && !hold.holds(b, 5000 + people::kHoldPressMs));
    }
    {   // Looking at somebody: the rotation's forward (-Z) points their way.
        const proto::Vec3 from{10, 5, 20};
        for (const auto& [dx, dz] : {std::pair{3.0f, 0.0f}, std::pair{0.0f, -2.0f}, std::pair{-1.0f, 1.0f}}) {
            const auto q = people::facing(from, {from.x + dx, 9, from.z + dz});
            const float fx = -2 * (q.x * q.z + q.y * q.w), fz = -(1 - 2 * (q.x * q.x + q.y * q.y));
            const float len = std::hypot(dx, dz);
            CHECK(std::abs(fx - dx / len) < 1e-4f && std::abs(fz - dz / len) < 1e-4f);
            CHECK(q.x == 0 && q.z == 0);
        }
    }
}
