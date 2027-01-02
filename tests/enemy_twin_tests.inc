void test_enemy_twin() {
    using namespace enemy_load;
    namespace et = enemy_twin;
    const auto spawn = [](const LoadSpec& s) { return *et::spawn_of(make_load(s)); };
    const auto id = [](const LoadSpec& s) { return spawn_identity(make_load(s)); };
    LoadSpec bandit;                       // an allowed schedule, element 7
    LoadSpec camp = bandit;                // a camp slot
    camp.origin = 'F', camp.origin_id = 1000010;
    LoadSpec road = bandit;                // no origin
    road.origin = '-';
    LoadSpec stage = bandit;               // a quest stage's sequence
    stage.origin = 'Q', stage.origin_id = 0x12345678;

    {   // The wire: 12 bytes, and nothing else goes in.
        const auto b = et::encode({0xB01F0007, id(camp)});
        CHECK(b.size() == 13);
        const auto m = et::decode(b);
        CHECK(m && m->copy == 0xB01F0007 && m->identity == id(camp) && !m->townsperson);
        CHECK(et::decode(et::encode({0xB01F0007, id(camp), true}))->townsperson);
        auto bad = b;
        bad[12] = 2;
        CHECK(!et::decode(bad));
        for (size_t n : {0, 4, 12, 14, 200}) CHECK(!et::decode(std::vector<uint8_t>(n, 'S')));
        CHECK(!et::decode(std::vector<uint8_t>(13, 0)));     // no kind of origin
        CHECK(!et::decode(std::vector<uint8_t>(13, 0xFF)));
    }
    {   // The schedule a copy goes without, put back from the identity its sender told, under our own stage number.
        constexpr uint32_t kTheirs = 0x20000303, kOurs = 0x20000111;
        for (const bool b4090 : {false, true}) {
            LoadSpec named = bandit;
            named.b4090 = b4090;
            // As the game writes it: the number after the hash and element, and all three again further on.
            const auto whole = [&](uint32_t stage) {
                auto v = make_load(named);
                const size_t t0 = origin_at(v)->t0;
                std::memcpy(v.data() + t0 + 50, &stage, 4);
                std::memcpy(v.data() + t0 + 600, v.data() + t0 + 42, 12);
                return v;
            };
            const size_t t0 = origin_at(make_load(named))->t0;
            auto sent = whole(kTheirs);  // and as strip_spawn_identity leaves it
            std::memset(sent.data() + t0 + 42, 0, 10);
            std::memset(sent.data() + t0 + 600, 0, 4);
            CHECK(stage_number(whole(kOurs)) == kOurs && !stage_number(sent) && !stage_number(make_load(camp)));
            auto load = sent;
            for (const LoadSpec& no_schedule : {camp, road, stage}) {
                CHECK(!restore_schedule(load, id(no_schedule), kOurs));
            }
            CHECK(!restore_schedule(load, id(named), 0) && !restore_schedule(load, id(named), 0x20000000));
            CHECK(load == sent);
            CHECK(restore_schedule(load, id(named), kOurs) == kTheirs && load == whole(kOurs));
            CHECK(!restore_schedule(load, id(named), kOurs));  // it names one already
            auto once = sent;  // no second place
            std::memset(once.data() + t0 + 600, 0, 12);
            auto twice = sent;  // two that look like it
            std::memcpy(twice.data() + t0 + 700, twice.data() + t0 + 600, 12);
            for (const auto& odd : {once, twice}) {
                load = odd;
                CHECK(!restore_schedule(load, id(named), kOurs) && load == odd);
            }
        }
        std::vector<uint8_t> short_load(0x40, 0);
        CHECK(!restore_schedule(short_load, id(bandit), kOurs) && short_load == std::vector<uint8_t>(0x40, 0));
        CHECK(!stage_number(short_load));
        const auto b = et::encode_pose({0xB01F0007, true});
        CHECK(b.size() == 5 && et::decode_pose(b)->copy == 0xB01F0007 && et::decode_pose(b)->holds);
        CHECK(!et::decode_pose(et::encode_pose({0xB01F0007, false}))->holds);
        auto bad = b;
        bad[4] = 2;
        CHECK(!et::decode_pose(bad));
        for (size_t n : {0, 4, 6, 13}) CHECK(!et::decode_pose(std::vector<uint8_t>(n, 1)));
    }
    {   // One identity in both worlds: a camp slot draws another individual in each.
        LoadSpec theirs = camp;
        theirs.key = 0xB0200999, theirs.variant = 54122, theirs.pos.x += 15.0f;
        CHECK(id(camp) == id(theirs));
        theirs.origin_id = 1000011;
        CHECK(id(camp) != id(theirs));
        LoadSpec same_number = camp;
        same_number.origin = 'S';
        CHECK(id(camp) != id(same_number));
        CHECK(identity_kind(id(camp)) == OriginKind::FactionNode && identity_kind(id(road)) == OriginKind::None);
        for (float v : {std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()}) {
            LoadSpec far = road;
            far.pos.x = v;
            CHECK(identity_kind(id(far)) == OriginKind::None);
        }
    }
    {   // Who can be one of a pair.
        CHECK(et::spawn_of(make_load(bandit)) && et::spawn_of(make_load(stage))->stage);
        CHECK(!spawn(bandit).stage && !spawn(camp).stage && !spawn(road).stage);
        LoadSpec open = stage;
        open.origin_id = 0x343A74A6;  // a sequence of the open world: the zone's
        CHECK(!spawn(open).stage);
        LoadSpec s = stage;
        s.variant = 54001;  // a boss of a stage: boss_share's
        CHECK(!et::spawn_of(make_load(s)));
        // Of no stage boss_share knows (a schedule, a camp, no origin): the guest saw two of it.
        for (const LoadSpec& where : {bandit, camp, road}) {
            LoadSpec unique = where, theirs = where;
            unique.variant = theirs.variant = 54001, theirs.key = 0xB0200999, theirs.pos.x += 2.0f;
            CHECK(!boss::stage_of(make_load(unique)) && et::spawn_of(make_load(unique)));
            const auto ours = et::spawn_of(make_load(unique)), copy = et::spawn_of(make_load(theirs));
            CHECK(ours && copy && et::same(*ours, *copy));
        }
        // Ours is hidden only if a camp or a schedule placed it: any other boss may be a quest's (4090).
        for (const char origin : {'S', 'F', '-', 'Q', '?'}) {
            LoadSpec unique = bandit;
            unique.variant = 54001, unique.origin = origin, unique.b4090 = true;
            CHECK(et::own_spawn(make_load(unique)).has_value() == (origin == 'S' || origin == 'F'));
            unique.variant = bandit.variant;
            CHECK(origin == '?' || et::own_spawn(make_load(unique)));
        }
        LoadSpec member = road;  // a boss in a camp stays its camp's: matched and hidden like the rest
        member.variant = 54001, member.b4090 = true, member.parent = 0xB0100009;
        CHECK(et::own_spawn(make_load(member)));
        s.origin = 'S', s.origin_id = bandit.origin_id;
        CHECK(from_quest_stage(make_load(stage)) && !from_quest_stage(make_load(open)) &&
              !from_quest_stage(make_load(s)) && !from_quest_stage(std::vector<uint8_t>(30, 0)));
        s = stage, s.origin = 'S';  // a quest's schedule: hidden with quests not shared, it blocked the guest's own
        CHECK(from_quest_stage(make_load(s)) && et::ours_stays(spawn(s), false));
        s = bandit, s.faction = 0;  // a civilian
        CHECK(!et::spawn_of(make_load(s)));
        s = bandit, s.type = 6;
        CHECK(!et::spawn_of(make_load(s)));
        CHECK(!et::spawn_of(std::vector<uint8_t>(30, 0)));
        CHECK(et::ours_stays(spawn(stage), false) && !et::ours_stays(spawn(stage), true) &&
              !et::ours_stays(spawn(bandit), false));
    }
    {   // The same enemy? By the spawn and the place.
        const auto at = [](LoadSpec s, float x) { return s.pos.x = x, s; };
        CHECK(et::same(spawn(at(camp, 0)), spawn(at(camp, 35))));
        CHECK(!et::same(spawn(at(bandit, 0)), spawn(at(bandit, 60))));  // the template's other site
        CHECK(!et::same(spawn(bandit), spawn(road)));                   // one with an origin, one without
        // No origin: 9.9 and 10.1 are two cells of 10 m, and still the same enemy.
        CHECK(id(at(road, 9.9f)) != id(at(road, 10.1f)));
        CHECK(et::same(spawn(at(road, 9.9f)), spawn(at(road, 10.1f))));
        CHECK(!et::same(spawn(at(road, 0)), spawn(at(road, 11))));
        LoadSpec other = road;
        other.variant = 50009;  // the same point drew another type of that faction
        CHECK(et::same(spawn(at(road, 0)), spawn(at(other, 2))) && !et::same(spawn(at(road, 0)), spawn(at(other, 4))));
        other.faction = 1000128;
        CHECK(!et::same(spawn(at(road, 0)), spawn(at(other, 2))));
        // The same camp slot: our guard, once we took the camp, is not the host's bandit; another gang's is.
        other = camp, other.faction = 1000131;  // Faction_Celeste_Hernand
        CHECK(!et::same(spawn(camp), spawn(other)) && !et::same(spawn(other), spawn(camp)));
        CHECK(et::same(spawn(other), spawn(other)));  // the host fights that guard: the same one here
        other.faction = 1000128;
        CHECK(et::same(spawn(camp), spawn(other)));
    }
    const uint32_t c1 = 0xB01F0001, c2 = 0xB01F0002, k1 = 0xB0100001, k2 = 0xB0100002, k3 = 0xB0100003;
    const auto at = [&](float x) {
        LoadSpec s = road;
        s.pos.x = x;
        return spawn(s);
    };
    {   // Two of a type side by side: one of ours for each copy, the nearest; a third stays.
        et::TwinBook b;
        b.told(c1, at(0).identity), b.told(c2, at(1.5f).identity);
        b.loaded(c1, at(0)), b.loaded(c2, at(1.5f));
        b.match({{k1, at(1.4f)}, {k2, at(0.1f)}, {k3, at(3)}});
        CHECK(b.ours_of(c1) == k2 && b.ours_of(c2) == k1);
        CHECK(b.hides(k1, 0) && b.hides(k2, 0) && !b.hides(k3, 0));
        b.match({{k3, at(3)}});  // again: nobody changes hands
        CHECK(b.ours_of(c1) == k2 && b.ours_of(c2) == k1 && !b.hides(k3, 0) && !b.hides(0, 0));
    }
    {   // Any order of the messages, a duplicate, and one that never comes.
        et::TwinBook b;
        b.loaded(c1, at(0));
        b.match({{k1, at(0)}});
        CHECK(!b.any() && !b.hides(k1, 0));  // the host has not said (or is an older build)
        b.told(c1, at(0).identity), b.told(c1, at(0).identity);
        CHECK(b.any());
        b.match({{k1, at(0)}});
        CHECK(b.hides(k1, 0));
        b.told(c1, at(0).identity);  // late duplicate: it keeps the pair
        CHECK(b.hides(k1, 0));
        b.told(c2, at(5).identity);  // told, not loaded: ours stays visible
        b.match({{k2, at(5)}});
        CHECK(!b.hides(k2, 0));
    }
    {   // The copy goes alive: ours comes back at once, and can be hidden again.
        et::TwinBook b;
        b.told(c1, at(0).identity), b.loaded(c1, at(0)), b.match({{k1, at(0)}});
        b.gone(c1, false);
        CHECK(!b.hides(k1, 0) && !b.any() && b.identity_of(c1) == at(0).identity);
        b.loaded(c1, at(0)), b.match({{k1, at(0)}});
        CHECK(b.hides(k1, 0));
        b.gone(c1, true);
        CHECK(!b.hides(k1, 0) && b.identity_of(c1) == 0);
        b.gone(c1, true), b.died(c1, 5);  // of a copy it does not know
        {
            et::TwinBook told_only;  // killed while it waited for its turn: its load says where the grave is
            told_only.told(c1, at(0).identity), told_only.died(c1, 10, at(0));
            CHECK(told_only.camp_here(at(30), 20) && !told_only.camp_here(at(100), 20));
        }
        CHECK(!b.any());
    }
    {   // A copy that never loaded (suppress_ours_back): it says which of ours comes back, and may still hide it later.
        et::TwinBook b;
        b.told(c1, at(0).identity), b.told(c2, at(1.5f).identity);
        b.loaded(c2, at(1.5f)), b.match({{k1, at(0)}, {k2, at(1.5f)}});
        b.loaded(c1, at(0)), b.match({{k1, at(0)}, {k2, at(1.5f)}});
        CHECK(b.ours_of(c1) == k1);
        b.gone(c1, false);
        CHECK(!b.hides(k1, 0) && b.hides(k2, 0));
        b.loaded(c1, at(0)), b.match({{k1, at(0)}});
        CHECK(b.hides(k1, 0));
    }
    {   // The zone hides a camp only once a copy of it is here.
        et::TwinBook b;
        b.told(c1, at(0).identity);
        CHECK(!b.camp_here(at(0), 0));
        b.loaded(c1, at(0));
        CHECK(b.camp_here(at(59), 0) && !b.camp_here(at(61), 0));
    }
    {   // A failed copy: ours that loads later stays, also once we removed the copy ourselves; not once the host did.
        et::TwinBook b;
        b.told(c1, at(0).identity);
        CHECK(!b.any_failed());
        b.failed(c1, at(0)), b.gone(c1, false);
        CHECK(b.any_failed() && b.stay({{k1, at(0)}}) == std::vector<uint32_t>{k1});
        b.gone(c1, true);
        CHECK(!b.any_failed() && b.stay({{k1, at(0)}}).empty());
    }
    {   // One failed copy names one enemy of ours, the nearest, and no standing copy takes that one.
        et::TwinBook b;
        LoadSpec nearer = camp, farther = camp;
        nearer.pos.x = camp.pos.x + 5, farther.pos.x = camp.pos.x + 15;
        b.told(c1, id(camp)), b.failed(c1, spawn(camp));
        const std::vector<std::pair<uint32_t, et::Spawn>> ours = {{k1, spawn(farther)}, {k2, spawn(nearer)}};
        CHECK(b.stay(ours) == std::vector<uint32_t>{k2});
        CHECK(b.stay(ours) == std::vector<uint32_t>{k2} && b.back_of(c1) == k2);
        b.told(c2, id(camp)), b.loaded(c2, spawn(camp)), b.match({{k2, spawn(nearer)}});
        CHECK(b.ours_of(c2) == 0 && !b.hides(k2, 0));
        b.loaded(c1, spawn(camp)), b.match({{k2, spawn(nearer)}});  // it loaded after all
        CHECK(b.back_of(c1) == 0 && b.hides(k2, 0));
    }
    {   // Ours that stays dies or is removed: the same enemy under a new key stays instead.
        et::TwinBook b;
        b.told(c1, at(0).identity), b.failed(c1, at(0), k1);
        CHECK(b.stay({}) == std::vector<uint32_t>{k1});
        b.ours_gone(k1);
        CHECK(b.stay({{k2, at(0)}}) == std::vector<uint32_t>{k2});
    }
    {   // Ours that stays is killed, then its corpse removed: no other of ours appears in its place.
        et::TwinBook b;
        b.told(c1, at(0).identity), b.failed(c1, at(0), k1);
        b.ours_died(k1), b.ours_gone(k1), b.ours_gone(k1);
        CHECK(b.stay({{k2, at(0)}}) == std::vector<uint32_t>{k1});
        b.loaded(c1, at(0)), b.failed(c1, at(0), k1), b.ours_gone(k1);  // asked again for the same copy
        CHECK(b.stay({{k2, at(0)}}) == std::vector<uint32_t>{k1});
    }
    {   // The host never said what the failed copy is: none of ours is it.
        et::TwinBook b;
        b.loaded(c1, at(0)), b.failed(c1, at(0));
        CHECK(b.stay({{k1, at(0)}}).empty());
    }
    {   // Where a copy died the camp stays here for 10 minutes.
        et::TwinBook b;
        b.told(c1, at(0).identity), b.loaded(c1, at(0)), b.died(c1, 1000), b.expire(6000);
        const uint64_t minute = 60000;
        CHECK(b.camp_here(at(0), 1000 + 9 * minute) && !b.camp_here(at(0), 1000 + 11 * minute));
        CHECK(!b.camp_here(at(61), 2000));
        b.told(c2, at(500).identity), b.failed(c2, at(500));  // failed and never died: no grave
        CHECK(!b.camp_here(at(500), 2000));
        b.died(c2, 2000);  // it died unseen
        CHECK(b.camp_here(at(500), 3000));
        b.clear();
        CHECK(!b.camp_here(at(0), 2000));
        for (uint32_t i = 0; i < 65; ++i) {
            const uint32_t c = 0xB01F0100 + i;
            b.told(c, at(0).identity), b.loaded(c, at(100.0f * i)), b.died(c, 1000), b.expire(6000);
        }
        CHECK(!b.camp_here(at(0), 7000) && b.camp_here(at(100), 7000) && b.camp_here(at(6400), 7000));
    }
    {   // The copy dies: ours stays hidden 5 s, also once the corpse is removed; then it comes back.
        et::TwinBook b;
        b.told(c1, at(0).identity), b.loaded(c1, at(0)), b.match({{k1, at(0)}});
        b.died(c1, 1000), b.died(c1, 4000);  // its death comes once
        b.gone(c1, true);
        CHECK(b.ours_of(c1) == k1 && b.hides(k1, 5999) && !b.hides(k1, 6000));
        b.match({{k2, at(0)}});  // a dead copy stands in for nobody new
        CHECK(!b.hides(k2, 1001));
        CHECK(b.expire(5999).empty() && b.ours_of(c1) == k1);
        CHECK(b.expire(6000) == std::vector<uint32_t>{k1} && b.ours_of(c1) == 0);
    }
    {   // Ours dies or is removed: forgotten; the living copy hides the one our server spawns next.
        et::TwinBook b;
        b.told(c1, at(0).identity), b.loaded(c1, at(0)), b.match({{k1, at(0)}});
        b.ours_gone(k1);
        CHECK(!b.hides(k1, 0) && b.ours_of(c1) == 0);
        b.match({{k2, at(0)}});
        CHECK(b.hides(k2, 0));
        b.died(c1, 1000), b.ours_gone(k2);
        CHECK(b.expire(6000).empty());  // killed in time: nothing outlived it
    }
    {   // The host restarted: its keys start over. And a key used again for another enemy.
        et::TwinBook b;
        b.told(c1, at(0).identity), b.loaded(c1, at(0)), b.match({{k1, at(0)}});
        b.clear();
        CHECK(!b.any() && !b.hides(k1, 0));
        b.told(c1, at(0).identity), b.loaded(c1, at(0)), b.match({{k1, at(0)}}), b.died(c1, 1000);
        b.told(c1, at(500).identity), b.loaded(c1, at(500));
        CHECK(b.ours_of(c1) == 0);
        b.match({{k2, at(500)}});
        CHECK(b.ours_of(c1) == k2);
    }
    {   // A flood of messages is bounded and does not push out the copies that are here.
        et::TwinBook b;
        b.told(c1, at(0).identity), b.loaded(c1, at(0)), b.match({{k1, at(0)}});
        for (uint32_t i = 100; i < 5000; ++i) b.told(0xB01F0000u + i, at(0).identity);
        CHECK(b.hides(k1, 0));
        size_t known = 0;
        for (uint32_t i = 100; i < 5000; ++i) known += b.identity_of(0xB01F0000u + i) != 0;
        CHECK(known < et::TwinBook::kMaxCopies);
    }
    {   // A camp that comes back whole: without who died, never waiting for them.
        for (const std::vector<uint8_t>& pad : {std::vector<uint8_t>{}, std::vector<uint8_t>{0, 0, 0}}) {
            LoadSpec leader = bandit;
            leader.children = {k1, k2, k3}, leader.pad = pad;
            auto load = make_load(leader);
            const size_t size = load.size();
            CHECK(!cut_ties(load, {0xB0100099}) && load.size() == size);
            CHECK(cut_ties(load, {k2, 0xB0100099}));
            auto tail = parse_tail(load);
            CHECK(tail && tail->children == std::vector<uint32_t>({k1, k3}) && tail->parent == 0);
            CHECK(load.size() == size - 4 && read_head(load) && last_transform(load) && id(leader) == spawn_identity(load));
            CHECK(cut_ties(load, {k1, k3}));
            tail = parse_tail(load);
            CHECK(tail && tail->children.empty());
            CHECK(zone_check(load, {}).verdict == Verdict::Yes);

            LoadSpec member = bandit;
            member.key = k1, member.parent = bandit.key, member.pad = pad;
            load = make_load(member);
            CHECK(!cut_ties(load, {k2}));
            CHECK(cut_ties(load, {bandit.key}));
            tail = parse_tail(load);
            CHECK(tail && tail->parent == 0 && zone_check(load, {}).verdict == Verdict::Yes);
        }
        std::vector<uint8_t> junk(8, 0xAA);
        CHECK(!cut_ties(junk, {k1}) && junk.size() == 8);
    }
    {   // What may be copied: a boss only while both share, a dragon (vehicle) never.
        const auto may = [](uint8_t type, uint32_t variant, bool shared) {
            Head h;
            h.type = type, h.variant = variant;
            return may_be_copied(h, shared);
        };
        CHECK(may(3, 50031, false) && may(3, 50031, true));
        CHECK(!may(3, 54001, false) && may(3, 54001, true));
        CHECK(!may(4, 54001, false) && may(4, 54001, true));
        for (uint8_t type : std::vector<uint8_t>{0, 4, 5, 6, 7}) CHECK(!may(type, 50031, true) && !may(type, 50031, false));
        for (uint8_t type : std::vector<uint8_t>{0, 5, 6, 7}) CHECK(!may(type, 54001, true));
    }
    {   // In battle beside the host: an enemy goes, a Greymane or a guard on our side does not until he turns on us.
        Head h;
        h.faction = 1000016;
        CHECK(is_enemy(h, false));
        for (uint32_t faction : {0u, 1000000u, 1000131u}) {
            h.faction = faction;
            CHECK(!is_enemy(h, false) && is_enemy(h, true));
        }
    }
    {   // A fight: a hostile one as soon as it turns on us; a townsman or a town's guard only with a blow or battle.
        CHECK(fights_us(1000016, false, true) && fights_us(1000100, false, true) && !fights_us(1000016, false, false));
        for (uint32_t faction : {0u, 1000000u, 1000006u, 1000131u, 1000999u}) {
            CHECK(!fights_us(faction, false, true) && fights_us(faction, true, false));
        }
    }
    {   // What the guest shows: a boss only while both share and it has none of its own; ours of a quest first.
        CHECK(et::copy_waits(true, false, false, false) && et::copy_waits(true, true, true, false));
        CHECK(!et::copy_waits(true, true, false, false) && !et::copy_waits(false, false, false, false));
        CHECK(et::copy_waits(false, false, false, true) && !et::copy_waits(false, true, false, false));
    }
    {   // The record: passers-by go first, the oldest; none takes a zone enemy's place.
        struct N {
            uint64_t seq;
            bool passer_by;
        };
        std::map<uint32_t, N> m = {{1, {5, false}}, {2, {3, true}}, {3, {2, true}}, {4, {1, false}}};
        CHECK(et::make_room(m, 5, true) && m.size() == 4);
        CHECK(et::make_room(m, 4, true) && !m.count(3));
        CHECK(et::make_room(m, 3, false) && !m.count(2));
        CHECK(!et::make_room(m, 2, true) && m.size() == 2);
        CHECK(et::make_room(m, 2, false) && !m.count(4) && m.count(1));
    }
    {   // The breaker: ten of one camp slot at once are no loop; one sent again and again is.
        SpawnBreaker b;
        CHECK(!b.note(42, 1000));
        for (int i = 0; i < 10; ++i) CHECK(!b.note(42, 1000, true));
        for (int i = 0; i < 3; ++i) CHECK(!b.note(42, 2000));
        CHECK(b.note(42, 3000));
        SpawnBreaker many;
        for (size_t i = 0; i < SpawnBreaker::kMaxPerMinute; ++i) CHECK(!many.note(42, 1000, i > 0));
        CHECK(many.note(42, 1000, true));  // the cap a minute counts them all
    }
}

// Where the host's enemies are (enemy_pos.h): several in one event, and what of it reaches the guest.
void test_enemy_pos() {
    const auto sample = [](uint32_t i) {
        return enemy_pos::Sample{0xB01F0000u + i, 1000 + i, {1.0f * i, 2, 3, 0, 0, 0, 1}};
    };
    for (uint32_t n : {0u, 1u, 24u, 25u, 26u, 50u, 56u}) {
        std::vector<proto::GameEvent> out = {{proto::EventKind::EnemyAct, std::vector<uint8_t>(6)}};
        for (uint32_t i = 1; i <= n; ++i) enemy_pos::append(out, sample(i));
        CHECK(out[0].payload.size() == 6 && out.size() == 1 + (n + 24) / 25);  // never behind an action's bytes
        uint32_t next = 1;
        for (size_t e = 1; e < out.size(); ++e) {
            const auto bytes = proto::encode(make(out[e]));
            CHECK(bytes.size() <= proto::kMaxPacketSize);
            const auto packet = proto::decode(bytes);
            const auto* ev = packet ? std::get_if<proto::GameEvent>(&packet->body) : nullptr;
            CHECK(ev && ev->kind == proto::EventKind::EnemyPos);
            for (const auto& s : enemy_pos::decode(ev ? ev->payload : std::vector<uint8_t>{})) {
                CHECK(s.copy == sample(next).copy && s.ts == sample(next).ts && s.at == sample(next).at);
                ++next;
            }
        }
        CHECK(next == n + 1);
    }
    // Any other size says nothing, whatever a modified game sends.
    for (size_t size = 0; size <= proto::kMaxEventPayload; ++size) {
        CHECK(enemy_pos::decode(std::vector<uint8_t>(size, 0xFF)).size() == (size % 40 ? 0 : size / 40));
    }
    // A minute of the biggest fight through the relay: every sweep of positions, and the rest the host sends (its own
    // moves, state, the enemies' actions and blows, acknowledgements: some 130 a second). Nothing may be dropped.
    namespace relay = net::relay;
    for (uint32_t moving : {16u, 28u, 56u, 88u}) {  // 88: with the townsfolk
        relay::RelayCore core(1, 2);
        net::RoomId room{};
        room[0] = 7;
        net::Endpoint host, guest;
        host.ip = 1, host.port = 1, guest.ip = 2, guest.port = 2;
        std::vector<relay::RelayCore::Out> to;
        core.on_datagram(host, relay::encode_join(room, relay::Role::Host), 1, to);
        core.on_datagram(guest, relay::encode_join(room, relay::Role::Guest), 1, to);
        const auto send = [&](uint32_t now, const std::vector<uint8_t>& bytes) {
            core.on_datagram(host, relay::encode(relay::Type::Data, room, bytes), now, to);
        };
        const std::vector<uint8_t> other(100);
        for (uint32_t now = 1000; now < 61000; now += 66) {
            for (int i = 0; i < 9; ++i) send(now, other);
            std::vector<proto::GameEvent> out;
            for (uint32_t i = 1; i <= moving; ++i) enemy_pos::append(out, sample(i));
            to.clear();
            for (const auto& ev : out) send(now, ev.payload);
            CHECK(to.size() == out.size());
        }
        CHECK(core.stats().rate_limited == 0);
    }
}

// Which of the host's enemies the guest gets, and in which order (enemy_zone.h).
void test_zone_pick() {
    const auto enemy = [](uint32_t key, uint32_t camp, bool copied, bool engaged, float d_host, float d_guest) {
        return ZoneEnemy{key, camp, copied, engaged, d_host, d_guest};
    };
    const auto has = [](const std::vector<ZoneEnemy>& all, uint32_t key) {
        return std::any_of(all.begin(), all.end(), [&](const ZoneEnemy& e) { return e.key == key; });
    };
    {   // The guest fights in a camp and the host walks away: the whole camp stays until the host's server drops it.
        std::set<uint32_t> copies;
        bool all_there = true, other_gone = false;
        for (float host = 100; host <= 224; host += 2) {
            std::vector<ZoneEnemy> all;
            for (uint32_t i = 0; i < 12; ++i) {  // 20 m apart, the guest at the near end; one in three in a fight
                const float x = 20.0f * i;
                if (host + x > 225) continue;  // not loaded
                all.push_back(enemy(1 + i, 1, copies.count(1 + i) != 0, i % 3 == 0, host + x, x));
            }
            all.push_back(enemy(50, 50, copies.count(50) != 0, false, host, 90));  // another one, nobody near it
            const auto loaded = all;
            CHECK(zone_pick(all, 150) == 150);
            for (const auto& e : loaded) {
                if (has(all, e.key)) copies.insert(e.key);
                else if (e.d_host > 170) copies.erase(e.key);
                if (e.camp == 1 && host > 100) all_there = all_there && copies.count(e.key);
            }
            other_gone = host > 170 && !copies.count(50);
        }
        CHECK(all_there && other_gone);
    }
    {   // One that shoots at the guest from afar stays too; one the guest does not have does not come from out there.
        std::vector<ZoneEnemy> all = {enemy(1, 1, true, true, 190, 90), enemy(2, 2, false, true, 190, 10),
                                      enemy(3, 3, true, false, 190, 61), enemy(4, 4, true, false, 190, 60)};
        zone_pick(all, 150);
        CHECK(all.size() == 2 && has(all, 1) && has(all, 4) && all[0].with_guest);
    }
    {   // 70 around: the ones in the guest's fight have their room, whoever else is nearer to the host.
        std::vector<ZoneEnemy> all;
        for (uint32_t i = 0; i < 60; ++i) all.push_back(enemy(100 + i, 100 + i, true, false, 52.0f + i, 150));
        for (uint32_t i = 0; i < 10; ++i) all.push_back(enemy(1 + i, 1, true, i == 0, 140.0f + i, 5));
        const float radius = zone_pick(all, 150);
        for (size_t i = 0; i < 10; ++i) CHECK(all[i].camp == 1 && all[i].with_guest);
        // Who is within the relayed radius, where the guest hides its own, is among the first kZoneMax.
        for (size_t i = kZoneMax; i < all.size(); ++i) CHECK(all[i].d_host > radius);
        CHECK(radius == all[kZoneMax - 1].d_host - 2.0f && radius > 80);
        // Nobody with the guest: the nearest to the host, as ever.
        for (auto& e : all) e.engaged = false, e.d_guest = 150;
        CHECK(zone_pick(all, 150) == 52.0f + 47 - 2 && !all[0].with_guest && all[0].d_host == 52.0f);
    }
    {   // More than there is room for, all in one fight around both players. As zone_tick() does it: copies out of
        // zone_pick()'s first kZoneMax make room, the others there get one.
        struct Actor {
            uint32_t camp;
            bool fights;
            float d;  // from both of us
        };
        std::map<uint32_t, Actor> actors;
        std::set<uint32_t> copies;
        for (uint32_t i = 0; i < 48; ++i) {
            actors[1 + i] = {1 + i / 6 * 6, i % 6 == 0, 30.0f + i}, copies.insert(1 + i);
        }
        int changes = 0;
        const auto tick = [&](float sway) {
            std::vector<ZoneEnemy> all;
            for (const auto& [key, a] : actors) {
                const float d = a.d + (key % 2 ? sway : -sway);
                all.push_back(enemy(key, a.camp, copies.count(key) != 0, a.fights, d, d));
            }
            const float radius = zone_pick(all, 150);
            std::set<uint32_t> next;
            for (size_t i = 0; i < all.size(); ++i) {
                if (i < kZoneMax) next.insert(all[i].key);
                else CHECK(!all[i].with_guest && all[i].d_host > radius);
            }
            for (uint32_t key : copies) changes += !next.count(key);
            copies = next;
        };
        tick(0);
        CHECK(changes == 0);
        for (uint32_t i = 0; i < 6; ++i) actors[100 + i] = {100, true, 10.0f + i};  // six more come up to us
        tick(0);
        for (uint32_t i = 0; i < 6; ++i) CHECK(copies.count(100 + i));  // the guest sees who strikes it
        for (uint32_t i = 0; i < 48; i += 6) CHECK(copies.count(1 + i));  // and nobody who fights vanished for them
        CHECK(changes == 6);
        for (int i = 0; i < 100; ++i) tick(i % 2 ? 4.0f : -4.0f);  // a few steps either way: none blinks
        CHECK(changes == 6);
    }
    {   // The guest's turns: who is after it, then the nearest, then who says no place.
        const proto::Vec3 me{100, 0, 100};
        const auto at = [&](float d) { return std::optional<proto::Vec3>({me.x + d, 50, me.z}); };
        CHECK(load_turn(true, at(90), me) < load_turn(false, at(1), me));
        CHECK(load_turn(true, at(3), me) < load_turn(true, at(90), me));
        CHECK(load_turn(false, at(3), me) < load_turn(false, at(90), me));
        CHECK(load_turn(false, at(290), me) < load_turn(false, std::nullopt, me));
    }
}
