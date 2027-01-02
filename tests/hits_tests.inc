// Blows between the two worlds (common/hit_batch.h). The messages are built with the positions
// the game's own parsers read (1.0.0.4090), written out here: the header must agree with them.
void test_hits() {
    namespace hb = cdmp::hit_batch;
    using hb::Bytes;
    const auto put32 = [](Bytes& b, size_t at, uint32_t v) { std::memcpy(b.data() + at, &v, 4); };
    const auto get32 = [](const Bytes& b, size_t at) { return hb::u32_at(b.data() + at); };
    {  // a blow with no target (tag 7, nothing after it): still names its attack
        Bytes f(hb::kFrameAccessor + 13 + 2, 0);
        f[0] = 4, f[hb::kFrameAccessor + 13] = 7;
        put32(f, hb::kFrameAccessor + 2, 0x2E437BC0), put32(f, hb::kFrameAccessor + 8, 25);
        const auto h = hb::frame_head(f.data(), f.size());
        CHECK(h && h->act == hb::act_key(0x2E437BC0, 25) && h->type == 0 && h->tag == 7);
        // Attack data, or a target: maybe a blow. Neither: not one.
        CHECK(hb::may_be_blow(0, 0) && hb::may_be_blow(0, 1) && hb::may_be_blow(3, 1));
        CHECK(!hb::may_be_blow(7, 0) && !hb::may_be_blow(3, 0));
        CHECK(!hb::frame_head(f.data(), f.size() - 1) && !hb::frame_head(f.data(), 0));
        f[hb::kFrameAccessor] = 1;  // a projectile's accessor does not fit in these bytes
        CHECK(!hb::frame_head(f.data(), f.size()));
        f[hb::kFrameAccessor] = 4;  // no such accessor
        CHECK(!hb::frame_head(f.data(), f.size()));
        f[hb::kFrameAccessor] = 0, f[0] = 2;  // a part of a split one
        CHECK(!hb::frame_head(f.data(), f.size()));
        put32(f, 5, 0xB01F0004);
        const auto copy = [](uint32_t v) { return v == 0xB01F0004; };
        CHECK(hb::find_u32(f.data(), f.size(), copy) == 0xB01F0004 && !hb::find_u32(f.data(), 8, copy));
    }
    constexpr uint32_t kEnemy = 0xB0100223, kOther = 0xB0200005, kOwn = 0xA0201740, kTheirCopy = 0xA010F001;
    {  // AttackByCollisionReq: our thrown or knocked thing hitting a copy goes on as a blow of 7 HP
        Bytes c(hb::kCollisionReqSize, 0);
        put32(c, 0, 0xB01F0004), put32(c, 4, kOwn), put32(c, 36, hb::kCollisionProjectile);
        const Bytes ev = hb::collision_guest_hit(c.data(), c.size(), kOwn, 0);
        CHECK(ev.size() == hb::kGuestHitSize && get32(ev, 0) == 0xB01F0004 && get32(ev, 4) == hb::kCollisionProjectile);
        // A frame no attack has: never the reaction learnt under (ProjectileInfo, 0), the finishing hit's.
        CHECK(get32(ev, 8) == hb::kCollisionFrame && ev[12] == 1 && get32(ev, hb::kGuestHitBase) == 7000);
        CHECK(get32(ev, hb::kGuestHitBasic) == 0);
        CHECK(get32(hb::collision_guest_hit(c.data(), c.size(), kOwn, 12.5), hb::kGuestHitBase) == 12500);
        CHECK(hb::collision_guest_hit(c.data(), c.size() - 1, kOwn, 0).empty());
        CHECK(hb::collision_guest_hit(c.data(), c.size(), 0, 0).empty());
        put32(c, 4, 0);  // no attacker: the world did it
        CHECK(hb::collision_guest_hit(c.data(), c.size(), kOwn, 0).empty());
        put32(c, 4, kEnemy);
        CHECK(hb::collision_guest_hit(c.data(), c.size(), kOwn, 0).empty());
        put32(c, 4, kOwn), put32(c, 36, 0);  // no ProjectileInfo: the game's server ignores it too
        CHECK(hb::collision_guest_hit(c.data(), c.size(), kOwn, 0).empty());
        uint64_t last = 0;  // one a second for each copy
        CHECK(hb::collision_due(last, 5000) && !hb::collision_due(last, 5999) && hb::collision_due(last, 6000));
    }
    // An attack (type 0) or a projectile (type 1) of `attacker` on `target`; 0x11: the bytes nobody reads.
    const auto ata = [&](uint8_t type, uint32_t target, uint32_t attacker) {
        Bytes b(type == 0 ? 208 : type == 1 ? 219 : type == 2 ? 196 : 205, 0x11);
        put32(b, 0, target), put32(b, 4, attacker), b[8] = 0xF7, b[0xC3] = type;
        if (type == 0) put32(b, 0xC5, 0x5A2EA805), put32(b, 0xCB, 4);
        if (type == 1) {
            put32(b, 0xC4, attacker), put32(b, 0xCC, 0xE912512D), put32(b, 0xD1, 3), b[0xD5] = 1;
            put32(b, 0xD6, attacker);
        }
        return b;
    };
    const auto aar = [&](uint32_t target, uint32_t source, uint32_t instance) {
        Bytes b(69, 0x11);
        put32(b, 0, target), put32(b, 0x1C, instance), put32(b, 0x2C, 0x79156D1B), put32(b, 0x30, 0x5A2EA805);
        put32(b, 0x41, source);
        return b;
    };
    const auto buff = [&](uint32_t target, uint32_t source, uint32_t instance, uint32_t id) {
        Bytes b(77, 0x11);
        put32(b, 0, target), put32(b, 4, id), put32(b, 0x14, instance), put32(b, 0x18, source);
        put32(b, 0x1C, target), put32(b, 0x49, id);
        return b;
    };

    {   // which attack: the same key from the request (+0x1FB) and from the server's answer (+0xC3)
        Bytes request(0x20A + 720, 0x11);
        const Bytes hit = ata(0, kEnemy, kOwn), arrow = ata(1, kEnemy, kOwn);
        std::copy(hit.begin() + 0xC3, hit.end(), request.begin() + 0x1FB);
        CHECK(hb::act_of(request.data() + hb::kFrameAccessor) == hb::act_key(0x5A2EA805, 4));
        CHECK(hb::act_of(hit.data() + hb::kAtaAccessor) == hb::act_key(0x5A2EA805, 4));
        CHECK(hb::act_of(arrow.data() + hb::kAtaAccessor) == hb::act_key(0xE912512D, 3 << 8 | 1));
        const uint8_t bare = 2;  // one byte and nothing after it
        CHECK(hb::act_of(&bare) == 2);
    }
    {   // the server's answer: exactly its size, whatever the kind of attack; the one before 3840 is refused
        for (uint8_t type = 0; type < 4; ++type) {
            Bytes b = ata(type, kEnemy, kOwn);
            CHECK(hb::is_attack_target(b.data(), b.size()));
            CHECK(!hb::is_attack_target(b.data(), b.size() - 1));
            b.push_back(0);
            CHECK(!hb::is_attack_target(b.data(), b.size()));
        }
        Bytes b = ata(0, kEnemy, kOwn);
        b[0xC3] = 200;
        CHECK(!hb::is_attack_target(b.data(), b.size()));
        CHECK(!hb::is_attack_target(b.data(), 0));
        for (uint32_t frame = 0; frame < 5; ++frame) {  // 200 B, its accessor 8 before: the frame where the type is now
            Bytes old(200, 0x11);
            old[0xBB] = 0, put32(old, 0xBD, 0x5A2EA805), put32(old, 0xC3, frame);
            CHECK(!hb::is_attack_target(old.data(), old.size()));
        }
    }
    {   // a restriction: whose blow it was
        const Bytes a = aar(kEnemy, kOwn, 77);
        CHECK(hb::restriction_source(a.data(), a.size()) == kOwn);
        CHECK(hb::restriction_source(a.data(), a.size() - 1) == 0);
        Bytes old(77, 0);  // before 3840: 77 B, the source at +0x49
        put32(old, 0, kEnemy), put32(old, 0x49, kOwn);
        CHECK(hb::restriction_source(old.data(), old.size()) == 0);
        const Bytes odd = aar(kEnemy, 0x5A2EA805, 77);
        CHECK(hb::restriction_source(odd.data(), odd.size()) == 0);  // something else stands there: moved again
    }
    {   // the restriction and its hit buff
        const Bytes a = aar(kEnemy, kOwn, 77), b = buff(kEnemy, kOwn, 77, 1104);
        CHECK(hb::pairs(a, b.data(), b.size()));
        CHECK(!hb::pairs(a, b.data(), 76));
        CHECK(!hb::pairs({}, b.data(), b.size()));  // the buff came first, or alone
        const auto other = [&](const Bytes& x) { return hb::pairs(a, x.data(), x.size()); };
        CHECK(!other(buff(kEnemy, kOwn, 78, 1104)));    // another blow's
        CHECK(!other(buff(kOther, kOwn, 77, 1104)));    // on another enemy
        CHECK(!other(buff(kEnemy, kOther, 77, 1104)));  // from another
        CHECK(!other(buff(kEnemy, kOwn, 77, 1021)) && !other(buff(kEnemy, kOwn, 77, 1023)));  // its damage
        const Bytes none = buff(kEnemy, kOwn, 0, 1104);
        CHECK(!hb::pairs(aar(kEnemy, kOwn, 0), none.data(), none.size()));  // zeros agree with zeros
    }
    {   // the same stagger on another enemy, from the other player's copy: nothing else changes
        const Bytes a0 = aar(kEnemy, kOwn, 77), b0 = buff(kEnemy, kOwn, 77, 1104);
        Bytes a = a0, b = b0;
        hb::retarget(a, b, kOther, kTheirCopy, 0x8000F001, proto::Vec3{1, 2, 3}, 0x1122334455667788);
        CHECK(hb::pairs(a, b.data(), b.size()));
        CHECK(get32(a, 0) == kOther && get32(a, 0x1C) == 0x8000F001 && get32(a, 0x41) == kTheirCopy);
        CHECK(get32(b, 0) == kOther && get32(b, 0x14) == 0x8000F001 && get32(b, 0x18) == kTheirCopy &&
              get32(b, 0x1C) == kOther);
        float y;
        std::memcpy(&y, b.data() + 0x2D, 4);
        CHECK(y == 2.0f && get32(b, 0x39) == 0x55667788 && get32(b, 0x45) == 0x11223344);
        for (size_t i = 0; i < a.size(); ++i) {
            const bool field = i < 4 || (i >= 0x1C && i < 0x20) || i >= 0x41;
            CHECK(field || a[i] == a0[i]);
        }
        for (size_t i = 0; i < b.size(); ++i) {
            const bool field = i < 4 || (i >= 0x14 && i < 0x20) || (i >= 0x29 && i < 0x35) || (i >= 0x39 && i < 0x49);
            CHECK(field || b[i] == b0[i]);
        }
        b = b0;
        hb::retarget(a, b, kOther, 0, 5, std::nullopt, 0);  // no position, no clock: the real ones stay
        CHECK(std::equal(b.begin() + 0x29, b.end(), b0.begin() + 0x29));
    }
    {   // the knock buff of the other player's enemy, onto our copy of it: only a hit reaction about that copy alone
        constexpr uint32_t kCopy = 0xB01F0003;
        Bytes good(77, 0);
        for (size_t at : {size_t{0x00}, size_t{0x1C}}) put32(good, at, kCopy);
        put32(good, 0x04, 1107), put32(good, 0x49, 1107), put32(good, 0x0C, 1), put32(good, 0x14, 0x80000005);
        put32(good, 0x18, kOwn);
        good[0x20] = 0x27, good[0x35] = 5, good[0x36] = 2, good[0x38] = 1;  // +0x20 as captured on 2976
        Bytes b = good, none;
        CHECK(hb::is_knock_buff(good.data(), good.size()) && hb::clean_knock_buff(b, kCopy));
        CHECK(b[0x20] == 0x2C);  // whatever came, the game gets 4090's "none"
        b[0x20] = good[0x20];
        CHECK(b == good);  // and nothing else changed
        CHECK(!hb::clean_knock_buff(b, kCopy + 1) && b == good && !hb::clean_knock_buff(none, kCopy));
        const auto bad = [&](size_t at, uint8_t v) {
            Bytes x = good;
            x[at] = v;
            return !hb::clean_knock_buff(x, kCopy);
        };
        CHECK(bad(0x00, 9) && bad(0x1C, 9));                  // about somebody else
        CHECK(bad(0x49, 0x52));                               // two buffs named
        Bytes damage = good;
        put32(damage, 0x04, 1021), put32(damage, 0x49, 1021);
        CHECK(!hb::is_knock_buff(damage.data(), damage.size()) && !hb::clean_knock_buff(damage, kCopy));
        CHECK(bad(0x08, 1) && bad(0x0C, 5) && bad(0x10, 2));  // a level or a count no hit buff had
        CHECK(bad(0x21, 1) && bad(0x22, 1));                  // a tagged actor
        CHECK(bad(0x35, 200) && bad(0x37, 2) && bad(0x38, 0) && bad(0x4C, 1));
        b = good;
        put32(b, 0x14, 0);
        CHECK(!hb::clean_knock_buff(b, kCopy));  // no instance
        b = good;
        put32(b, 0x29, 0x7FC00000);
        CHECK(!hb::clean_knock_buff(b, kCopy));  // NaN
    }
    {   // a layout that moved is said once; one odd message among good ones never is
        hb::LayoutCheck moved, fine;
        int said = 0;
        for (int i = 0; i < 50; ++i) said += moved.saw(false);
        CHECK(said == 1);
        CHECK(fine.saw(true));
        for (int i = 0; i < 50; ++i) CHECK(!fine.saw(i % 2 == 0));
    }
    {   // PlayerHit: how their player reacts, and garbage in its place
        const Bytes head(20, 7);
        const hb::Reaction plain{ata(1, kOwn, kEnemy), {}, {}};
        const hb::Reaction full{ata(0, kOwn, kEnemy), aar(kOwn, kEnemy, 9), buff(kOwn, kEnemy, 9, 1104)};
        for (const auto* r : {&plain, &full}) {
            Bytes ev = head;
            hb::put_reaction(ev, *r);
            CHECK(ev.size() <= proto::kMaxEventPayload);
            const auto back = hb::read_reaction(ev);
            CHECK(back && back->ata == r->ata && back->aar == r->aar && back->buff == r->buff);
            for (size_t n = 0; n < ev.size(); ++n) CHECK(!hb::read_reaction(Bytes(ev.begin(), ev.begin() + n)));
            ev.push_back(0);
            CHECK(!hb::read_reaction(ev));
            ev.pop_back();
            for (const size_t at : {0x71, 0x79, 0x8B, 0x93}) {  // where it landed: not a number
                Bytes bad = ev;
                put32(bad, 23 + at, 0x7FC00000);
                CHECK(!hb::read_reaction(bad));
            }
            Bytes silent = ev;
            silent[20] = 0;
            CHECK(!hb::read_reaction(silent));
            uint32_t seed = 1;
            for (int i = 0; i < 20000; ++i) {
                Bytes bad = ev;
                for (int k = 0; k < 3; ++k) {
                    seed = seed * 1664525u + 1013904223u;
                    bad[20 + (seed >> 8) % (i % 2 ? 3 : bad.size() - 20)] = static_cast<uint8_t>(seed >> 24);
                }
                const auto x = hb::read_reaction(bad);
                CHECK(!x || (hb::is_attack_target(x->ata.data(), x->ata.size()) &&
                             (x->aar.size() == 69 ? x->buff.size() == 77 : x->aar.empty() && x->buff.empty())));
            }
        }
        Bytes old(16, 7);  // of a mod from before: 200 + 77 + 77 B
        old.insert(old.end(), {3, 200, 0});
        old.resize(16 + 3 + 200 + 77 + 77);
        CHECK(!hb::read_reaction(old));
    }
    {   // a blow lands when its swing does on screen: never before, in order, each as often as it came (the
        // session drops repeats), and not at all when the loop stood still for a second
        const auto blow = [](uint8_t id) { return proto::GameEvent{proto::EventKind::PlayerHit, {id}}; };
        const auto ids = [](const std::vector<proto::GameEvent>& v) {
            Bytes out;
            for (const auto& e : v) out.push_back(e.payload.at(0));
            return out;
        };
        hb::DelayedBlows q;
        CHECK(q.take(5000).empty());
        q.add(1300, blow(1)), q.add(1310, blow(2)), q.add(1310, blow(2)), q.add(1700, blow(3));
        CHECK(q.take(1299).empty());
        CHECK(ids(q.take(1300)) == Bytes{1});
        CHECK((ids(q.take(1699)) == Bytes{2, 2}));
        CHECK(q.take(1699).empty());
        CHECK(ids(q.take(2699)) == Bytes{3});  // 999 ms late: a slow loop
        q.add(3000, blow(4)), q.add(4000, blow(5));
        CHECK(ids(q.take(4000)) == Bytes{5});  // 1 s late: gone, the one after it is not
        for (int i = 0; i < 1000; ++i) q.add(5000, blow(6));  // a flood
        CHECK(q.take(5000).size() == 128);
        q.add(6000, blow(7));
        CHECK(ids(q.take(6000)) == Bytes{7});
    }
    {   // dodged by eye: clearly out of its reach when the swing lands here
        CHECK(!hb::dodged(1.5f, 1.5f) && !hb::dodged(1.5f, 4.0f));  // it stood close: its weapon still reaches
        CHECK(hb::dodged(1.5f, 4.1f) && hb::dodged(1.5f, 50.0f));
        CHECK(!hb::dodged(9.0f, 11.0f) && hb::dodged(9.0f, 11.1f));  // a big one
        CHECK(!hb::dodged(0.0f, 60.0f));                             // an arrow, or not known
        for (const float garbage : {-1.0f, NAN, -INFINITY, INFINITY}) CHECK(!hb::dodged(garbage, 60.0f));
        CHECK(!hb::dodged(1.5f, NAN));
        // It stands right behind the fixed fields the receiver reads, before the templates.
        static_assert(hb::kPlayerHitReach == 4 + 4 + 8 && hb::kPlayerHitHead == hb::kPlayerHitReach + sizeof(float));
    }
    {   // may their blow land on our boss?
        CHECK(!hb::boss_refusal(true, false, 500000, false));
        CHECK(hb::boss_refusal(false, false, 500000, false));
        CHECK(hb::boss_refusal(true, true, 500000, false));
        CHECK(hb::boss_refusal(true, false, -1, false));  // also after a restart, until its HP moves
        CHECK(hb::boss_refusal(true, false, 500000, true));
    }
    {   // it takes no damage: our own player's last two blows did nothing, a moment ago
        hb::Boss b;
        CHECK(!b.invulnerable(1000));
        b.our_blow(1000);
        CHECK(!b.invulnerable(1000));  // one alone: a parry
        b.our_damage(0);
        b.our_blow(1400);
        CHECK(b.invulnerable(1400) && b.invulnerable(4399));
        CHECK(!b.invulnerable(4400));  // we have not tried since
        b.our_blow(5000);
        CHECK(b.invulnerable(5000));
        b.our_damage(14000);
        CHECK(!b.invulnerable(5000));
    }
    {   // what their blows leave: 1 HP, and room for one of ours, a critical
        const auto alone = [](hb::Boss b, int64_t hp) {
            for (uint64_t t = 0; t < 30000; t += 100) hp -= b.take(50, hp, t) * int64_t{1000};
            return hp;
        };
        hb::Boss fresh, hurt;
        hurt.our_damage(5000), hurt.our_damage(28000), hurt.our_damage(14000);
        CHECK(alone(fresh, 300000) == 1000);
        CHECK(alone(fresh, 300999) == 1999);
        CHECK(alone(hurt, 300000) == 57000);
        CHECK(alone(hurt, 40000) == 40000);
        CHECK(fresh.take(0x7FFFFFFF, 300000, 0) == 299);
        CHECK(fresh.take(50, 300000, 3499) == 0);   // that one may still be on its way
        CHECK(fresh.take(50, 300000, 3500) == 50);  // lost: what it would have taken is there again
        CHECK(fresh.take(-5, 300000, 9000) == 0 && fresh.take(50, 0, 9000) == 0 && fresh.take(50, -1, 9000) == 0);
    }
    {   // A fight: their blows leave with our game's next message (it may stall; after 3 s they are dropped) or
        // get lost, come twice, and the HP we go by is late. None of theirs ever takes the last HP of the boss.
        int ours = 0, stood = 0;
        bool killed_by_theirs = false;
        for (uint32_t fight = 1; fight <= 1000; ++fight) {
            uint32_t seed = fight * 2654435761u;
            const auto dice = [&](uint32_t n) { return seed = seed * 1664525u + 1013904223u, (seed >> 8) % n; };
            hb::Boss boss;
            boss.our_damage(28000);
            int64_t hp = 900000, seen = hp;                         // its own, and the last we were told
            std::deque<std::pair<uint64_t, int64_t>> queue, told;  // when, HP x1000
            uint64_t stalled = 0, our_next = 0;
            for (uint64_t t = 0; t < 30000 && hp > 0; t += 10) {
                for (; !told.empty() && told.front().first <= t; told.pop_front()) seen = told.front().second;
                if (dice(400) == 0) stalled = t + dice(5000);
                if (t >= stalled && dice(3) == 0) {
                    for (const auto& [at, theirs] : queue) {
                        if (t - at > 3000) continue;
                        hp -= theirs;
                        killed_by_theirs |= hp <= 0;
                        told.emplace_back(t + 20, hp);
                    }
                    queue.clear();
                    if (hp > 0 && t >= our_next && dice(20) == 0) {
                        hp -= dice(8) ? 1000 * (5 + dice(24)) : 56000;
                        told.emplace_back(t + 20, hp);
                        our_next = t + 100;
                        ours += hp <= 0;
                    }
                }
                for (uint32_t n = dice(fight % 2 ? 7 : 200) ? 0 : 1 + dice(2); n; --n) {  // 15 a second, or few
                    const int64_t theirs = boss.take(static_cast<int32_t>(1 + dice(120)), seen, t) * int64_t{1000};
                    if (theirs && dice(10)) queue.emplace_back(t, theirs);
                }
            }
            stood += hp > 0;
        }
        CHECK(!killed_by_theirs);
        CHECK(ours > 800 && ours + stood == 1000);  // and ours still ends it
    }
    {   // The other player's boss fell, so ours is finished while they still hit it: our finishing blow (all but
        // 1 HP by request, then a hit) and theirs, in either order, never add up to its last HP by request.
        int finished = 0, by_request = 0;
        for (uint32_t fight = 1; fight <= 1000; ++fight) {
            uint32_t seed = fight * 2654435761u;
            const auto dice = [&](uint32_t n) { return seed = seed * 1664525u + 1013904223u, (seed >> 8) % n; };
            hb::Boss boss;
            hb::DownToOne down;
            boss.our_damage(20000);
            int64_t hp = 400000, seen = hp;
            std::deque<std::pair<uint64_t, int64_t>> queue, told;  // when, HP x1000; 0: our hit
            uint64_t stalled = 0, lands = 0;                        // our hit flies first
            for (uint64_t t = 1; t < 30000 && hp > 0; t += 10) {
                for (; !told.empty() && told.front().first <= t; told.pop_front()) seen = told.front().second;
                if (dice(400) == 0) stalled = t + dice(5000);
                if (t >= stalled && dice(3) == 0) {
                    for (const auto& [at, taken] : queue) {
                        if (t - at > 3000) continue;
                        if (!taken) lands = t + 60;
                        hp -= taken;
                        told.emplace_back(t + 20, hp);
                    }
                    queue.clear();
                    by_request += hp <= 0;
                }
                if (t == lands && hp > 0) {
                    hp -= 7000;
                    finished += hp <= 0;
                    told.emplace_back(t + 20, hp);
                }
                const auto finish = [&] {  // guest_hits_finish
                    if (dice(20) || down.on_its_way(1, t) || !boss.may_finish(t)) return;
                    if (const int64_t above = (seen - 1) / 1000; above > 0) queue.emplace_back(t, above * 1000);
                    queue.emplace_back(t, 0);
                    down.sent[1] = t;
                };
                const auto theirs = [&] {  // apply_hit
                    if (dice(fight % 2 ? 20 : 400)) return;
                    const auto damage = static_cast<int32_t>(1 + dice(120));
                    const int64_t taken = boss.take(damage, seen, t) * int64_t{1000};
                    if (taken) queue.emplace_back(t, taken);
                };
                if (dice(2)) finish(), theirs();
                else theirs(), finish();
            }
        }
        CHECK(by_request == 0);
        CHECK(finished == 1000);
    }
    {   // ...nor does it wait for as long as they strike a boss that has much left, or that its stage lets go no lower
        hb::Boss boss;
        uint64_t t = 10000;
        for (; boss.take(20, 2000000, t), !boss.may_finish(t + 50) && t < 60000; t += 250) {}
        CHECK(t < 10000 + hb::kLandsMs + 250);
        CHECK(boss.take(20, 2000000, t + hb::kLandsMs) == 0);  // while it is on its way
        CHECK(boss.take(20, 2000000, t + 50 + hb::kLandsMs) == 20);
    }
    {   // finishing an enemy: a hit, a second one 300 ms later, the cheat only at 600
        CHECK(hb::next_finish(1, 0) == hb::Finish::Wait && hb::next_finish(1, 299) == hb::Finish::Wait);
        CHECK(hb::next_finish(1, 300) == hb::Finish::Hit);
        CHECK(hb::next_finish(2, 299) == hb::Finish::Wait && hb::next_finish(2, 300) == hb::Finish::Cheat);
        CHECK(hb::next_finish(0, 1u << 30) == hb::Finish::Hit);  // stunned at 0 HP: at once
        LoadSpec camp, node, none, scene, quest, cut;
        node.origin = 'F', node.origin_id = 1000010;
        none.origin = '-';
        scene.origin = 'Q';
        quest.origin_id = 0x12345678;  // a schedule that is not one of the open world's
        cut.origin = '?';
        for (const LoadSpec& s : {camp, node, none}) {
            const auto o = enemy_load::origin(make_load(s));
            CHECK(hb::may_cheat(o, false, true) && hb::may_cheat(o, true, false));
            CHECK(!hb::may_cheat(o, false, false));
        }
        for (const LoadSpec& s : {scene, quest, cut}) {  // a quest's stage placed it, or may have
            const auto o = enemy_load::origin(make_load(s));
            for (const bool stunned : {false, true}) {
                for (const bool fighting : {false, true}) CHECK(!hb::may_cheat(o, stunned, fighting));
            }
        }
    }
    {   // its HP comes off once while that may still be on its way, each enemy for itself
        hb::DownToOne down;
        CHECK(!down.on_its_way(1, 1000));
        down.sent[1] = 1000;
        CHECK(down.on_its_way(1, 1000) && down.on_its_way(1, 1000 + hb::kLandsMs - 1) && !down.on_its_way(2, 1300));
        CHECK(!down.on_its_way(1, 1000 + hb::kLandsMs) && down.sent.empty());
    }
    {   // an attack staggers when (nearly) every blow of it did
        CHECK(hb::mostly_staggers(2, 2) && !hb::mostly_staggers(1, 1));
        CHECK(hb::mostly_staggers(10, 8) && !hb::mostly_staggers(10, 7));
    }
    // ---- which way a blow goes
    const auto put_v = [](Bytes& b, size_t at, proto::Vec3 v) { hb::put(b, at, v); };
    const auto near_v = [](const Bytes& b, size_t at, float x, float y, float z) {
        const auto v = hb::vec3_at(b, at);
        return std::fabs(v.x - x) < 0.01f && std::fabs(v.y - y) < 0.01f && std::fabs(v.z - z) < 0.01f;
    };
    const auto angle_of = [](const Bytes& b) {
        float a;
        std::memcpy(&a, b.data() + 0x68, 4);
        return a;
    };
    const auto quat_of = [](const Bytes& b) {
        proto::Quat q;
        std::memcpy(&q, b.data() + 0xA3, sizeof q);
        return q;
    };
    for (const uint8_t type : {uint8_t{0}, uint8_t{1}}) {
        Bytes hit = ata(type, kEnemy, kOwn);
        put_v(hit, 0x2D, {3, 2, 4});
        hit[0x2C] = 0;  // it does not turn its target
        const auto aimed = [&](proto::Vec3 from, proto::Vec3 at, std::optional<proto::Quat> rot) {
            Bytes b = hit;
            hb::place_hit(b, at);
            CHECK(hb::aim(b, from, at, rot));
            for (size_t i = 0; i < b.size(); ++i) {
                const bool field = (i >= 0x2D && i < 0x39) || (i >= 0x68 && i < 0x6C) || (i >= 0x71 && i < 0x89) ||
                                   (i >= 0x8B && i < 0xB3);
                CHECK(field || b[i] == hit[i]);
            }
            return b;
        };
        const proto::Quat identity{};
        Bytes b = aimed({0, 0, 0}, {0, 0, -5}, identity);  // hit from behind
        CHECK(near_v(b, 0x2D, 0, 2, -5) && near_v(b, 0x8B, 0, 1, 0) && near_v(b, 0x97, 0, 1, 0));
        CHECK(std::fabs(std::fabs(angle_of(b)) - 3.1416f) < 0.01f);
        CHECK(std::fabs(quat_of(b).y) < 0.01f && std::fabs(quat_of(b).w - 1) < 0.01f);
        CHECK(std::fabs(angle_of(aimed({0, 0, 0}, {0, 0, -5}, proto::Quat{0, 1, 0, 0}))) < 0.01f);  // facing it
        b = aimed({0, 0, 0}, {5, 0, 0}, identity);
        CHECK(near_v(b, 0x2D, 5, 2, 0) && std::fabs(angle_of(b) - 1.5708f) < 0.01f);
        CHECK(std::fabs(quat_of(b).y + 0.7071f) < 0.01f && std::fabs(quat_of(b).w - 0.7071f) < 0.01f);
        b = aimed({0, 0, 0}, {0, 0, 5}, std::nullopt);
        CHECK(near_v(b, 0x2D, 0, 2, 5) && std::fabs(std::fabs(quat_of(b).y) - 1) < 0.01f);
        CHECK(std::memcmp(b.data() + 0x68, hit.data() + 0x68, 4) == 0);
        // The two kills of the evening test.
        b = aimed({-10682.64f, 557.7f, -4182.10f}, {-10684.0f, 557.7f, -4180.3f}, identity);
        CHECK(near_v(b, 0x2D, -3.01f, 2, 3.99f) && near_v(b, 0x97, -10682.64f, 558.7f, -4182.10f));
        b = aimed({-10692.30f, 557.7f, -4176.70f}, {-10695.4f, 557.7f, -4175.2f}, identity);
        CHECK(near_v(b, 0x2D, -4.50f, 2, 2.18f));

        for (const float x : {0.0f, NAN}) {  // no direction: nothing written
            Bytes same = hit;
            CHECK(!hb::aim(same, {x, 0, 0}, {0, 0, 0}, identity) && same == hit);
        }
        Bytes less(hit.begin(), hit.end() - 1);
        const Bytes less0 = less;
        CHECK(!hb::aim(less, {0, 0, 0}, {5, 0, 0}, identity) && less == less0);

        b = hit;
        put_v(b, 0x71, {100, 50, 100});
        const Bytes b0 = b;
        CHECK(hb::aim(b, {0, 0, 0}, {5, 0, 0}, identity));
        CHECK(std::equal(b.begin() + 0x71, b.begin() + 0x89, b0.begin() + 0x71));
        CHECK(near_v(b, 0x8B, 95, 50, 100) && near_v(b, 0x97, 95, 50, 100));

        put_v(b, 0x71, {100, 100, 100}), put_v(b, 0x7D, {101, 100, 100});
        hb::place_hit(b, {200, 9, 300});
        CHECK(near_v(b, 0x71, 200, 10, 300) && near_v(b, 0x7D, 201, 10, 300));
        put_v(b, 0x71, {100, 100, 100}), put_v(b, 0x7D, {0, 0, 1});  // a direction, not a point by it
        hb::place_hit(b, {200, 9, 300});
        CHECK(near_v(b, 0x7D, 0, 0, 1));

        // A blow that turns its target (flags 0x10, +0x2C), learnt towards -Z and turned to face its attacker, given
        // towards +X: the target turns with it and the blow stays frontal.
        Bytes turns = hit;
        turns[0x2C] = 1;
        put_v(turns, 0x2D, {0, 2, -5});
        hb::put(turns, 0x28, 3.14159265f);
        const auto yaw_in = [](const Bytes& m) {
            float y;
            std::memcpy(&y, m.data() + 0x28, 4);
            return y;
        };
        b = turns;
        CHECK(hb::aim(b, {0, 0, 0}, {5, 0, 0}, identity));
        CHECK(std::fabs(yaw_in(b) - 1.5708f) < 0.01f && std::fabs(angle_of(b)) < 0.01f);
        b = turns;  // a real answer to this very blow: its yaw stays, the angle is against the target's rotation
        CHECK(hb::aim(b, {0, 0, 0}, {5, 0, 0}, identity, false));
        CHECK(yaw_in(b) == yaw_in(turns) && std::fabs(angle_of(b) - 1.5708f) < 0.01f);
        turns[8] = 0xE7;  // without that flag the game does not turn it: the yaw stays
        b = turns;
        CHECK(hb::aim(b, {0, 0, 0}, {5, 0, 0}, identity));
        CHECK(yaw_in(b) == yaw_in(turns) && std::fabs(angle_of(b) - 1.5708f) < 0.01f);
    }
    {   // the answer to a finishing hit of ours, and nothing else
        for (const uint32_t projectile : {0xF2EE2678u, 0xF653A168u}) {
            Bytes b = ata(1, kEnemy, kOwn);
            put32(b, 0xCC, projectile);
            CHECK(hb::finisher_target(b.data(), b.size(), kOwn) == kEnemy);
            CHECK(!hb::finisher_target(b.data(), b.size(), kOther) && !hb::finisher_target(b.data(), b.size(), 0));
            CHECK(!hb::finisher_target(b.data(), b.size() - 1, kOwn));
        }
        const Bytes arrow = ata(1, kEnemy, kOwn), melee = ata(0, kEnemy, kOwn);
        CHECK(!hb::finisher_target(arrow.data(), arrow.size(), kOwn));
        CHECK(!hb::finisher_target(melee.data(), melee.size(), kOwn));
    }
    {   // [coop] finish_push: the collision's 11 m/s becomes the knock of their blow, or a sword's; never a faster one
        const auto knocks = [](const Bytes& b, float speed, float factor) {
            float got[2];
            std::memcpy(got, b.data() + 0x41, sizeof got);
            return got[0] == speed && got[1] == factor;
        };
        const auto with = [&](float speed, float factor) {
            Bytes b = ata(1, kEnemy, kOwn);
            hb::put(b, 0x41, speed), hb::put(b, 0x45, factor);
            return b;
        };
        const Bytes collision = with(11.f, 1.5f);
        Bytes got = collision;
        CHECK(hb::soften_knock(got, with(9.f, 1.f)) && knocks(got, 9.f, 1.f));
        got = collision;
        CHECK(hb::soften_knock(got, {}) && knocks(got, 1.f, 1.f));
        // A learnt line with garbage, or with no factor: a sword's.
        for (const Bytes& bad : {with(NAN, 1.f), with(500.f, 1.f), with(6.f, 0.f), with(6.f, NAN), with(-1.f, 1.f)}) {
            got = collision;
            CHECK(hb::soften_knock(got, bad) && knocks(got, 1.f, 1.f));
        }
        got = with(0.5f, 1.f);
        CHECK(!hb::soften_knock(got, {}) && !hb::soften_knock(got, with(9.f, 1.f)) && knocks(got, 0.5f, 1.f));
        // The reaction to an attack of theirs we never used is another's answer: its 9 m/s goes.
        got = with(9.f, 1.f);
        CHECK(hb::soften_knock(got, {}) && knocks(got, 1.f, 1.f));
        // Too short to hold both numbers (a learnt line may be anything): left alone.
        Bytes cut(0x45, 0);
        hb::put(cut, 0x41, 9.f);
        const Bytes before = cut;
        CHECK(!hb::soften_knock(cut, {}) && cut == before);
    }
    {   // [coop] finish_swing: which blow of ours stands in for the finisher's answer, and how it arrives
        Bytes hard = ata(0, kOther, kOwn);
        hard[8] = 0xF7;
        put_v(hard, 0x2D, {0, 0, 3});
        put_v(hard, 0x71, {100, 100, 100});
        hb::put(hard, 0x41, 9.0f);
        Bytes soft = hard;
        hb::put(soft, 0x41, 1.0f);
        CHECK(hb::better_swing(hard, {}) && hb::better_swing(soft, hard) && hb::better_swing(soft, soft));
        CHECK(!hb::better_swing(hard, soft));
        Bytes blocked = soft, still = soft;
        blocked[8] = 0xE7;
        put_v(still, 0x2D, {0, 0, 0});
        Bytes projectile = ata(1, kOther, kOwn);
        projectile[8] = 0xF7;
        put_v(projectile, 0x2D, {0, 0, 3});
        CHECK(!hb::better_swing(blocked, {}) && !hb::better_swing(still, {}) && !hb::better_swing(projectile, {}));

        const auto got = hb::swing_at(soft, kEnemy, kTheirCopy, {0, 0, 0}, {5, 0, 0}, proto::Quat{});
        CHECK(got && got->size() == soft.size());
        if (got) {  // shorter than the 219 B answer it replaces, on this enemy, from this side
            CHECK(got->size() < 219);
            CHECK(hb::u32_at(got->data()) == kEnemy && hb::u32_at(got->data() + 4) == kTheirCopy);
            CHECK(near_v(*got, 0x71, 5, 1, 0) && near_v(*got, 0x2D, 3, 0, 0) && near_v(*got, 0x97, 0, 1, 0));
        }
        CHECK(!hb::swing_at({}, kEnemy, kTheirCopy, {0, 0, 0}, {5, 0, 0}, proto::Quat{}));
    }
    // ---- their enemies' blows on us
    const auto us_at = [](int64_t hp, int64_t max) {
        hb::OurHp us;
        us.told(hp, max, false, 1);
        return us;
    };
    // As player_hits asks for it: what it takes is on its way at once.
    const auto blow = [](hb::OurHp& us, int64_t damage, uint64_t t) {
        const auto b = us.take(damage, true, t);
        if (b.damage) us.sent.emplace_back(t, b.damage);
        return b;
    };
    {   // two in one loop, before our server answers: 60 HP, blows of 30 and 35. The second one kills
        auto us = us_at(60000, 1000000);
        const auto first = blow(us, 30000, 10000), second = blow(us, 35000, 10000);
        CHECK(first.damage == 30000 && !first.lethal);
        CHECK(second.damage == 29000 && second.lethal);
    }
    {   // each waits for its own answer: a heal or an enemy of our own world is none
        auto us = us_at(100000, 1000000);
        blow(us, 30000, 10000), blow(us, 40000, 10010);
        CHECK(us.left(10010) == 30000);
        us.told(101000, 1000000, true, 10020);
        CHECK(us.left(10020) == 31000);
        us.told(91000, 1000000, false, 10030);
        CHECK(us.left(10030) == 21000);
        us.told(61000, 1000000, true, 10040);  // the first one landed
        CHECK(us.left(10040) == 21000 && us.sent.size() == 1);
        us.told(21000, 1000000, true, 10050);
        CHECK(us.left(10050) == 21000 && us.sent.empty());
        blow(us, 5000, 10060);  // lost: the game sent nothing for 3 s
        CHECK(us.left(10060 + hb::kLandsMs - 1) == 16000 && us.left(10060 + hb::kLandsMs) == 21000);
    }
    {   // one alone never kills, whatever it takes; the next one does, also when we stood at 1 HP for long
        auto us = us_at(60000, 100000);
        const auto big = blow(us, 90000, 10000);
        CHECK(big.damage == 50000 && !big.lethal);  // half our max HP
        CHECK(blow(us, 90000, 10100).damage == 0);  // and no more within that second
        us.told(1000, 100000, true, 10200);
        for (const uint64_t t : {60000, 90000}) {
            const auto warning = blow(us, 5000, t), last = blow(us, 5000, t + 4999);
            CHECK(!warning.damage && !warning.lethal && !last.damage && last.lethal);
        }
        CHECK(!us.take(5000, false, 95000).lethal);  // a duel, or deaths by them switched off
    }
    {   // at 0 HP and no death, whatever took us there: not for good
        auto us = us_at(20000, 100000);
        us.told(0, 100000, true, 10000);
        CHECK(us.corpse(10000) && us.corpse(10000 + hb::kFinishTryMs - 1));  // the death comes a moment later
        CHECK(!us.corpse(10000 + hb::kFinishTryMs));
        CHECK(!blow(us, 5000, 20000).lethal && blow(us, 5000, 20100).lethal);
        us.died = true;
        CHECK(us.corpse(90000));
        us.told(100000, 100000, true, 90000);
        CHECK(!us.corpse(90000) && !us.died);
    }
    {   // at full HP since we came in our server has said nothing: the game's figure lets the first blow land
        hb::OurHp us;
        us.seen(0, 0, 10);  // its stats were not read
        CHECK(us.hp == -1 && !us.from_game);
        us.seen(300000, 300000, 20);
        CHECK(us.hp == 300000 && us.max == 300000 && us.from_game);
        CHECK(blow(us, 26000, 1000).damage == 26000);
        us.seen(274000, 300000, 1010);  // the game has it already, our server's answer not yet: counted once
        CHECK(us.left(1010) == 274000);
        us.told(274000, 300000, true, 1020);
        CHECK(!us.from_game && us.sent.empty() && us.left(1020) == 274000);
        us.seen(5000, 300000, 1030);  // from then on only the server's word
        CHECK(us.hp == 274000);
    }
    {   // nothing judged on the game's figure kills or takes the last HP, and it follows the game meanwhile
        hb::OurHp us;
        us.seen(20000, 300000, 10);
        const auto first = blow(us, 90000, 1000), second = blow(us, 90000, 1100);
        CHECK(first.damage == 19000 && !first.lethal && !second.damage && !second.lethal);
        us.seen(9000, 300000, 1100 + hb::kLandsMs);  // no answer came: the game's newer figure
        CHECK(us.hp == 9000 && !blow(us, 90000, 1100 + hb::kLandsMs).lethal);
        us.seen(0, 300000, 1100 + 2 * hb::kLandsMs);  // dead by something the server did not say
        CHECK(us.hp == -1 && !us.from_game);
    }
    {   // a load: the HP from before is forgotten, and the game's stands in without killing
        auto us = us_at(20000, 300000);
        blow(us, 5000, 1000);
        us.loading();
        us.seen(300000, 300000, 1500);
        CHECK(us.from_game && us.hp == 300000 && !blow(us, 90000, 2000).lethal);
    }
    {   // Many fights, half of them with enemies of our own world too: the requests alone never take us to 0, and we
        // always die in the end.
        int deaths = 0, stuck_at_0 = 0;
        for (uint32_t fight = 1; fight <= 1000; ++fight) {
            uint32_t seed = fight * 2654435761u;
            const auto dice = [&](uint32_t n) { return seed = seed * 1664525u + 1013904223u, (seed >> 8) % n; };
            int64_t hp = 300000;
            auto us = us_at(hp, hp);
            const bool natives = fight % 2;
            bool dead = false;
            struct Told {
                uint64_t at;
                int64_t hp;
                bool by_nobody;
            };
            std::deque<std::pair<uint64_t, int64_t>> queue;  // when, HP x1000; 0: the blow that kills
            std::deque<Told> told;
            uint64_t lands = 0;  // the blow that kills flies first
            for (uint64_t t = 1; t < 120000 && !dead; t += 10) {
                for (; !told.empty() && told.front().at <= t; told.pop_front()) {
                    us.told(told.front().hp, 300000, told.front().by_nobody, t);
                }
                if (dice(4) == 0) {  // the game's next message
                    for (const auto& [at, taken] : queue) {
                        if (!taken) lands = t + 60;
                        hp = std::max<int64_t>(hp - taken, 0);
                        stuck_at_0 += !hp && !natives;
                        told.push_back({t + 20, hp, true});
                    }
                    queue.clear();
                }
                if (t == lands) {
                    hp = std::max<int64_t>(hp - 7000, 0);
                    dead = !hp;
                    told.push_back({t + 20, hp, true});
                }
                if (natives && hp > 0 && dice(300) == 0) {
                    hp = std::max<int64_t>(hp - 1000 * (5 + dice(40)), 0);
                    dead |= !hp;
                    told.push_back({t + 20, hp, false});
                }
                if (hp > 0 && dice(200) == 0) told.push_back({t + 20, hp = std::min<int64_t>(hp + 1000, 300000), true});
                for (uint32_t n = dice(40) ? 0 : 1 + dice(3); n; --n) {
                    if (us.corpse(t)) break;
                    const auto b = blow(us, 1000 * (1 + dice(60)), t);
                    if (b.damage) queue.emplace_back(t, b.damage);
                    if (b.lethal) queue.emplace_back(t, 0);
                }
            }
            deaths += dead;
        }
        CHECK(stuck_at_0 == 0);
        CHECK(deaths == 1000);
    }
    {
        // An attack neither game has learnt counts like the sender's basic attack: the base most of its attacks have.
        std::map<int, cdmp::LearntCombat::Attack> learnt;
        CHECK(hb::basic_base_x10(learnt) == 0);
        learnt[0].blows = 5;  // never did damage
        learnt[1].base_votes = {{60, 20}};
        CHECK(hb::basic_base_x10(learnt) == 60);
        learnt[2].base_votes = {{240, 2}, {480, 1}};
        CHECK(hb::basic_base_x10(learnt) == 240);  // a tie: the higher one
        learnt[3].base_votes = {{60, 1}};
        learnt[4].base_votes = {{240, 1}};
        learnt[5].base_votes = {{240, 1}};
        CHECK(hb::basic_base_x10(learnt) == 240);
        // Used last, after the three known before it; off the network, so only above 0 and cut.
        const auto base = [](int32_t theirs, double ours, double measured, int32_t basic) {
            return hb::guest_base(theirs, ours, measured, basic, 120.0, 13.0);
        };
        CHECK(base(7000, 8, 9, 24000).hp == 7);
        CHECK(base(0, 8, 9, 24000).hp == 8);
        CHECK(base(0, 0, 9, 24000).hp == 9);
        CHECK(base(0, 0, 0, 24000).hp == 24);
        CHECK(std::string_view(base(0, 0, 0, 24000).source) == "their basic attack");
        CHECK(base(0, 0, 0, 0).hp == 13 && base(-1, 0, 0, -24000).hp == 13);
        CHECK(base(0, 0, 0, INT32_MAX).hp == 120);
    }
    {   // What lasts into another session: two blows that differ only in what is not kept leave the same template.
        uint32_t seed = 7;
        const auto noise = [&](size_t n) {
            Bytes b(n);
            for (auto& v : b) seed = seed * 1664525u + 1013904223u, v = static_cast<uint8_t>(seed >> 24);
            return b;
        };
        Bytes hit = ata(0, kEnemy, kOwn);
        hit[0x2C] = 0;
        hb::put(hit, 0x2D, proto::Vec3{3, 2, 4});
        hb::put(hit, 0x71, proto::Vec3{100, 50, 100});
        hb::put(hit, 0x7D, proto::Vec3{101, 50, 100});
        const auto kept = hb::portable_ata(hit.data(), hit.size());
        CHECK(kept && kept->size() == hit.size());
        if (kept) {
            CHECK(hb::portable_ata(kept->data(), kept->size()) == kept);  // the file is checked with it too
            CHECK(hb::act_of(kept->data() + hb::kAtaAccessor) == hb::act_of(hit.data() + hb::kAtaAccessor));
            // Every byte of it that is not listed here is the old blow's in no way.
            const std::pair<size_t, size_t> mine[] = {{0x08, 1}, {0x10, 1}, {0x20, 1}, {0x24, 4},  {0x2C, 13},
                                                      {0x41, 8}, {0x65, 2}, {0x6C, 1}, {0x71, 24}, {0x89, 2},
                                                      {0xC3, 6}, {0xCB, 4}};
            Bytes other = noise(hit.size());
            for (const auto& [at, n] : mine) std::copy_n(hit.begin() + at, n, other.begin() + at);
            CHECK(hb::portable_ata(other.data(), other.size()) == kept);
            const proto::Vec3 zero{};
            CHECK(hb::u32_at(kept->data()) == 0 && hb::u32_at(kept->data() + 4) == 0);
            CHECK(std::memcmp(kept->data() + 0x8B, &zero, 12) == 0 && std::memcmp(kept->data() + 0x97, &zero, 12) == 0);
            CHECK((*kept)[0xC9] == 0 && (*kept)[0xCA] == 0 && (*kept)[0xCF] == 0);
            uint64_t struck = 0;
            std::memcpy(&struck, kept->data() + 0x39, 8);
            CHECK(struck != 0);  // the client skips the knock of a blow at time 0
        }
        // Only a clean blow of an action: not blocked, not a projectile's, not another size.
        Bytes blocked = hit;
        blocked[8] = 0x84;
        CHECK(!hb::portable_ata(blocked.data(), blocked.size()));
        const Bytes arrow = ata(1, kEnemy, kOwn);
        CHECK(!hb::portable_ata(arrow.data(), arrow.size()));
        CHECK(!hb::portable_ata(hit.data(), hit.size() - 1) && !hb::portable_ata(nullptr, 0));
        // Sent at another enemy it comes out as the blow itself would, turned too.
        hit[0x2C] = 1;
        hb::put(hit, 0x28, 2.5f);
        const auto turns = hb::portable_ata(hit.data(), hit.size());
        CHECK(turns.has_value());
        if (turns) {
            Bytes a = hit, b = *turns;
            const proto::Vec3 at{-20, 3, 8}, from{-21, 3, 10};
            hb::place_hit(a, at), hb::place_hit(b, at);
            CHECK(hb::aim(a, from, at, proto::Quat{}) && hb::aim(b, from, at, proto::Quat{}));
            for (const size_t f : {0x28, 0x2D, 0x31, 0x35, 0x68, 0x71, 0x75, 0x79, 0x7D, 0x81, 0x85, 0x8B, 0x97, 0xA7}) {
                float x = 0, y = 0;
                std::memcpy(&x, a.data() + f, 4), std::memcpy(&y, b.data() + f, 4);
                CHECK(std::fabs(x - y) < 0.001f);
            }
        }
        // The same for a stagger: restriction, attack and levels; retarget() writes the rest.
        Bytes r = aar(kEnemy, kOwn, 77), b = buff(kEnemy, kOwn, 77, 1104);
        CHECK(hb::portable_stagger(r, b));
        const auto keep = [&](const Bytes& from, size_t n, std::initializer_list<std::pair<size_t, size_t>> at) {
            Bytes other = noise(n);
            for (const auto& [i, len] : at) std::copy_n(from.begin() + i, len, other.begin() + i);
            return other;
        };
        Bytes r2 = keep(r, r.size(), {{0x2C, 8}, {0x3D, 4}});
        Bytes b2 = keep(b, b.size(), {{4, 4}, {0x0C, 1}, {0x10, 1}, {0x20, 1}, {0x35, 4}});
        CHECK(hb::portable_stagger(r2, b2) && r2 == r && b2 == b);
        CHECK(hb::u32_at(r.data()) == 0 && hb::u32_at(r.data() + 0x41) == 0 && hb::u32_at(b.data() + 0x18) == 0);
        hb::retarget(r, b, kOther, kTheirCopy, 0x8000F001, std::nullopt, 0);
        CHECK(hb::pairs(r, b.data(), b.size()));
        Bytes odd = buff(kEnemy, kOwn, 77, 1021), odd_r = aar(kEnemy, kOwn, 77);  // damage, not a stagger
        const Bytes before = odd;
        CHECK(!hb::portable_stagger(odd_r, odd) && odd == before);
    }
    {
        // Our finisher from (10, 0, 10) on an enemy 3 m along +x and 4 m along +z.
        const cdmp::proto::Vec3 from{10, 0, 10}, at{13, 1, 14};
        const auto hit = hb::finisher_dir(from, at, false), arrow = hb::finisher_dir(from, at, true);
        CHECK(std::abs(hit.x + 0.6f) < 1e-3f && hit.y == 0 && std::abs(hit.z + 0.8f) < 1e-3f);  // back to the attacker
        CHECK(std::abs(arrow.x - 0.6f) < 1e-3f && std::abs(arrow.z - 0.8f) < 1e-3f);           // the way it flies
        CHECK(hb::finisher_dir(at, at, false).x == 0);
    }
}
