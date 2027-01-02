namespace item_test {
using namespace item_offer;
using GW = Giver::What;
using TW = Taker::What;
constexpr uint32_t kOwn = 0xA0100001;

Bytes item_value(uint64_t no, uint32_t key, int64_t count, uint16_t enchant = 0) {
    Bytes b = plain_item(key, count);
    put(b, 0, no), put(b, 0xC, enchant);
    return b;
}
Bytes added(uint32_t owner, const std::vector<Bytes>& items) {
    Bytes b(12);
    b[0] = 4, put(b, 1, owner);
    for (const Bytes& i : items) b.insert(b.end(), i.begin(), i.end());
    return b;
}
Bytes discard(uint16_t bag, uint16_t slot, int64_t count) {
    Bytes b(kDiscardReqSize);
    put(b, 0, bag), put(b, 2, slot), put(b, 4, count);
    return b;
}
Bytes removed(uint32_t owner, uint16_t reason, int64_t count, uint16_t slot, uint64_t no, uint16_t bag) {
    Bytes b(30);
    b[0] = 4, put(b, 1, owner), put(b, 6, reason);
    put(b, 10, count), put(b, 18, slot), put(b, 20, no), put(b, 28, bag);
    return b;
}
Bytes object_load(uint32_t actor, uint32_t key, int64_t count, uint8_t type = 7) {
    Bytes b(120);
    put(b, 0, uint16_t{118});
    b[2] = type, put(b, 3, actor), put(b, 61, key), put(b, 65, count);
    return b;
}
Bytes answer(uint32_t owner) {
    Bytes b(4);
    put(b, 0, owner);
    return b;
}
template <class Events, class What>
size_t count_of(const Events& events, What w) {
    return static_cast<size_t>(std::count_if(events.begin(), events.end(), [&](const auto& e) { return e.what == w; }));
}

void messages() {
    const Msg offer{Type::Offer, 0x1122334455667788, 1234, 3};
    CHECK(encode(offer).size() == 18 && decode(encode(offer)) == offer);
    for (Type t : {Type::Take, Type::Grant, Type::Gone}) {
        const Msg m{t, 7};
        CHECK(encode(m).size() == 10 && decode(encode(m)) == m);
    }
    Bytes b = encode(offer);
    for (size_t n = 0; n < b.size(); ++n) CHECK(!decode(Span(b).first(n)));  // cut anywhere
    b.push_back(0);
    CHECK(!decode(b));
    CHECK(!decode(encode({Type::Offer, 1, 0, 3})) && !decode(encode({Type::Offer, 1, 5, 0})));
    for (int type : {0, 5, 255}) {
        Bytes bad = encode({Type::Take, 1});
        bad[1] = static_cast<uint8_t>(type);
        CHECK(!decode(bad));
    }
    Bytes newer = encode({Type::Take, 1});
    newer[0] = 2;
    CHECK(!decode(newer));
}

void what_can_be_given() {
    const Facts plain{99, true, false, false, false};
    CHECK(!why_not(plain, 0, 1) && !why_not(plain, 0, 99));
    CHECK(why_not(std::nullopt, 0, 1) && why_not(plain, 0, 100) && why_not(plain, 0, 0) && why_not(plain, 0, -1));
    CHECK(std::string(why_not(plain, 3, 1)) == "it would lose its upgrades");
    Facts f = plain;
    f.equipment = true, f.max_stack = 1;
    CHECK(std::string(why_not(f, 0, 1)) == "it would lose its upgrades");
    f = plain, f.money = true;
    CHECK(why_not(f, 0, 1));
    f = plain, f.discardable = false;
    CHECK(why_not(f, 0, 1));
    f = plain, f.blocked = true;
    CHECK(why_not(f, 0, 1));
    f = plain, f.own_bag = true;  // a quest item, even one that may be thrown away
    CHECK(why_not(f, 0, 1));
    f = plain, f.max_stack = 1;
    CHECK(why_not(f, 0, 1));
    f.max_stack = INT64_MAX;
    CHECK(!why_not(f, 0, UINT32_MAX) && why_not(f, 0, int64_t{UINT32_MAX} + 1));

    const auto name = [](std::string_view s) {
        return clean_name(Span(reinterpret_cast<const uint8_t*>(s.data()), s.size()));
    };
    CHECK(name(std::string_view("Iron Ore\0junk", 13)) == "Iron Ore");
    CHECK(name(std::string_view("Jalape\xC3\xB1o\0", 10)) == "Jalape\xC3\xB1o");
    CHECK(name("no end").empty() && name(std::string_view("a\nb\0", 4)).empty());
    CHECK(name(std::string_view("\xEC\xB2\xA0\0", 4)).empty() && name(std::string_view("{x}\0", 4)).empty());
    CHECK(name(std::string_view("bad\xC3\0", 5)).empty());
}

void records() {
    const Bytes b = plain_item(0x01020304, 5);
    CHECK(b.size() == 393 && get<uint64_t>(b, 0) == UINT64_MAX && get<uint32_t>(b, 8) == 0x01020304);
    CHECK(get<uint16_t>(b, 0xC) == 0 && get<int64_t>(b, 0xE) == 5);
    // The game's own empty value (its constructor run on build 4090): every byte that is not 0.
    std::vector<size_t> ff, x12;
    for (size_t i = 0x16; i < b.size(); ++i) {
        if (b[i] == 0xFF) ff.push_back(i);
        else if (b[i] == 0x12) x12.push_back(i);
        else CHECK(b[i] == 0);
    }
    std::vector<size_t> want{0x40, 0x47, 0x4E, 0x55, 0x5C, 0x5E};
    for (size_t i = 0; i < 12; ++i) {
        for (size_t at : {0x64, 0x69, 0x6A, 0x6B}) want.push_back(at + i * 15);
    }
    for (size_t at : {0x11C, 0x11D, 0x11E, 0x11F}) want.push_back(at);
    CHECK(ff == want);
    CHECK((x12 == std::vector<size_t>{0x140, 0x145, 0x14A, 0x14F, 0x154, 0x159}));

    const Bytes two = added(kOwn, {item_value(11, 100, 4), item_value(12, 200, 1, 6)});
    const auto items = items_in(two, 12);
    CHECK(items.size() == 2 && items[1].no == 12 && items[1].key == 200 && items[1].enchant == 6 && items[0].count == 4);
    CHECK(items_in(Span(two).first(two.size() - 1), 12).empty() && items_in({}, 12).empty());

    Bytes worn = b;  // Trace gifts: only what differs, run by run
    CHECK(differences(b, worn).empty());
    worn[0xC] = 0x0A, worn[0x140] = 1, worn[0x141] = 0xAB, worn[392] = 5;
    CHECK(differences(b, worn) == " +00C=0A +140=01AB +188=05");
}

// Message v2 and what is taken over from a value of theirs.
void gear() {
    const Bytes value = plain_item(100, 1);
    for (Type2 t : {Type2::Offer, Type2::Take, Type2::Grant, Type2::Held, Type2::Gone, Type2::Refuse}) {
        const Msg2 m{t, 0x1122334455667788, carries_item(t) ? value : Bytes{}};
        Bytes b = encode(m);
        CHECK(b.size() == (carries_item(t) ? 10 + kItemSize : 10) && decode2(b) == m);
        for (size_t n = 0; n < b.size(); ++n) CHECK(!decode2(Span(b).first(n)));
        b.push_back(0);
        CHECK(!decode2(b));
        CHECK(!decode(encode(m)));  // the older build says it does not understand it
    }
    CHECK(!decode2(encode({Type2::Offer, 1, plain_item(0, 1)})) && !decode2(encode({Type2::Grant, 1, plain_item(5, 0)})));
    CHECK(!decode2(encode({Type2::Offer, 1, Bytes(kItemSize - 1)})) && !decode2(encode(Msg{Type::Take, 1})));
    for (int type : {0, 7, 255}) {
        Bytes bad = encode({Type2::Take, 1, {}});
        bad[1] = static_cast<uint8_t>(type);
        CHECK(!decode2(bad));
    }

    // A weapon: refinement 10, wear, two sockets with one gem, its own look; numbered, priced and placed in their bag.
    constexpr uint32_t kSword = 500, kGem = 600;
    Facts sword{1, true, false, true, false};
    sword.max_endurance = 100, sword.enchant_levels = 11, sword.max_sockets = 3;
    const auto known = [](uint32_t key) { return key == kSword || key == kGem; };
    Bytes w = plain_item(kSword, 1);
    put(w, 0, uint64_t{77}), put(w, 0x16, int64_t{120}), put(w, 0x26, uint16_t{4}), put(w, 0x181, uint8_t{1});
    put(w, 0x0C, uint16_t{10}), put(w, 0x28, uint16_t{77}), put(w, 0x114, kSword);
    put(w, 0x3A, kGem), put(w, 0x3E, uint16_t{3}), put(w, 0x5D, uint8_t{2}), w[0x40] = 0;
    const Checked got = checked_item(w, sword, known);
    CHECK(!got.why && got.item.size() == kItemSize);
    Bytes want = w;
    put(want, 0, UINT64_MAX), put(want, 0x16, int64_t{0}), put(want, 0x26, uint16_t{0}), put(want, 0x181, uint8_t{0});
    CHECK(got.item == want);

    const auto refused = [&](auto change, const Facts& f) {
        Bytes v = w;
        change(v);
        const Checked c = checked_item(v, f, known);
        return c.why && c.item.empty();
    };
    const auto same = [](Bytes&) {};
    CHECK(refused([](Bytes& v) { put(v, 8, uint32_t{0}); }, sword));
    CHECK(refused([](Bytes& v) { put(v, 0xE, int64_t{2}); }, sword));  // it does not stack
    CHECK(refused([](Bytes& v) { put(v, 0xE, int64_t{0}); }, sword));
    CHECK(refused([](Bytes& v) { put(v, 0x0C, uint16_t{11}); }, sword));
    CHECK(refused([](Bytes& v) { put(v, 0x28, uint16_t{101}); }, sword));
    CHECK(refused([](Bytes& v) { put(v, 0x5D, uint8_t{4}); }, sword));
    CHECK(refused([](Bytes& v) { put(v, 0x3A, uint32_t{601}); }, sword));   // a gem we do not know
    CHECK(refused([](Bytes& v) { put(v, 0x48, uint32_t{kGem}); }, sword));  // a gem past the sockets it has
    CHECK(refused([](Bytes& v) { put(v, 0x114, uint32_t{601}); }, sword));
    CHECK(refused([](Bytes& v) { v[0x64] = 1; }, sword));                    // a dye
    CHECK(refused([](Bytes& v) { v[0x140] = 3; }, sword));                   // an added stat
    CHECK(refused([](Bytes& v) { put(v, 0x183, uint16_t{1}); }, sword));     // sharpness
    CHECK(refused([](Bytes& v) { v[0x182] = 1; }, sword));                   // locked
    CHECK(checked_item(Span(w).first(kItemSize - 1), sword, known).why && checked_item(w, std::nullopt, known).why);
    for (auto spoil : {+[](Facts& f) { f.money = true; }, +[](Facts& f) { f.own_bag = true; },
                       +[](Facts& f) { f.blocked = true; }, +[](Facts& f) { f.discardable = false; },
                       +[](Facts& f) { f.use_immediately = true; }, +[](Facts& f) { f.equipment = false; },
                       +[](Facts& f) { f.max_sockets = 1; }}) {
        Facts f = sword;
        spoil(f);
        CHECK(refused(same, f));
    }
    Facts ore{99, true, false, false, false};
    CHECK(!checked_item(plain_item(kSword, 99), ore, known).why && checked_item(plain_item(kSword, 100), ore, known).why);
    ore.max_sockets = 5;
    Bytes socketed = plain_item(kSword, 3);
    socketed[0x5D] = 1;
    CHECK(checked_item(socketed, ore, known).why);  // what stacks has no sockets

    CHECK((differing_bytes(w, want) == std::vector<uint16_t>{0, 1, 2, 3, 4, 5, 6, 7, 0x16, 0x26, 0x181}));
    CHECK(differing_bytes(w, w).empty());
}

// The thrower's side of the game's own messages.
void throwing() {
    const Bytes known = added(kOwn, {item_value(50, 100, 9), item_value(51, 200, 1, 4)});
    {   // dropped on the ground, in any order of the answers
        const auto run = [&](std::vector<int> order) {
            ThrowWatch w;
            w.on_items(known, 12);
            w.on_request(discard(2, 7, 3), 1000);
            CHECK(!w.take(1000));
            for (int step : order) {
                if (step == 0) w.on_removed(removed(kOwn, kPopToGround, 3, 7, 50, 2), kOwn);
                if (step == 1) w.on_answer(answer(kOwn), kOwn, true);
                if (step == 2) {
                    w.on_load(object_load(0xD0, 100, 4));         // somebody else's
                    w.on_load(object_load(0xD1, 100, 3, 3));      // not an object
                    Bytes both = object_load(0xD2, 7, 3);         // two in one message
                    const Bytes mine = object_load(0xD3, 100, 3);
                    both.insert(both.end(), mine.begin(), mine.end());
                    w.on_load(both);
                }
                if (step != order.back()) CHECK(!w.take(1010));
            }
            const auto t = w.take(1010);
            CHECK(t && !t->problem && t->key == 100 && t->count == 3 && t->object == 0xD3 && !w.take(1011));
            CHECK(t && fate(*t) == std::string("it lies on the ground"));
        };
        run({0, 1, 2});
        run({2, 1, 0});
        run({1, 2, 0});
    }
    ThrowWatch w;
    w.on_items(known, 12);
    const auto throw_it = [&](uint16_t reason, uint64_t no, uint32_t now) {
        w.on_request(discard(2, 7, 1), now);
        w.on_removed(removed(kOwn, reason, 1, 7, no, 2), kOwn);
        w.on_answer(answer(kOwn), kOwn, true);
    };
    throw_it(kPopDestroyed, 51, 1000);  // gone at once
    auto t = w.take(1001);
    CHECK(t && !t->problem && t->key == 200 && t->enchant == 4 && !t->object && t->no == 51);
    CHECK(t && fate(*t) == std::string("destroyed by the throw"));
    throw_it(kPopDestroyed, 99, 2000);  // never seen before
    t = w.take(2001);
    CHECK(t && t->problem && !t->key);
    throw_it(5, 50, 3000);  // another reason
    t = w.take(3001);
    CHECK(t && t->problem);
    throw_it(kPopToGround, 50, 4000);  // never appears on the ground
    CHECK(!w.take(4000 + ThrowWatch::kAnswerMs));
    t = w.take(4001 + ThrowWatch::kAnswerMs);
    CHECK(t && t->problem && !t->object);
    CHECK(t && fate(*t) == std::string("it was not seen on the ground"));  // not "destroyed"
    throw_it(kPopDestroyed, 50, 9000);  // long before the link: forgotten
    CHECK(!w.take(9001 + 2 * ThrowWatch::kAnswerMs) && !w.take(9002));
    w.on_request(discard(2, 7, 1), 20000);  // refused
    w.on_answer(answer(kOwn), kOwn, false);
    CHECK(!w.take(20001) && !w.take(20001 + ThrowWatch::kAnswerMs));
    w.on_request(discard(2, 7, 1), 30000);  // answers about others, another slot, another bag, another count
    w.on_removed(removed(kOwn + 1, kPopDestroyed, 1, 7, 50, 2), kOwn);
    w.on_removed(removed(kOwn, kPopDestroyed, 1, 8, 50, 2), kOwn);
    w.on_removed(removed(kOwn, kPopDestroyed, 1, 7, 50, 3), kOwn);
    w.on_removed(removed(kOwn, kPopDestroyed, 2, 7, 50, 2), kOwn);
    w.on_answer(answer(kOwn + 1), kOwn, true);
    w.on_answer(answer(kOwn), kOwn, true);
    CHECK(!w.take(30001));
    t = w.take(30001 + ThrowWatch::kAnswerMs);
    CHECK(t && t->problem);
    w.on_request(Bytes(kDiscardReqSize - 1), 40000);  // another layout
    CHECK(!w.take(40001 + ThrowWatch::kAnswerMs));
}

void giving() {
    Giver g(0xABCD);
    CHECK(g.offer(100, 3, 0xD3, 1000) && g.out.size() == 1);
    const uint64_t id = g.out[0].id;
    CHECK(g.mine(id) && !g.mine(id ^ (uint64_t{1} << 40)) && g.out[0].key == 100 && g.out[0].count == 3);
    g.out.clear();
    CHECK(g.tick(1010).empty() && g.out.empty());
    g.on_take(id);
    auto e = g.tick(1020);
    CHECK(e.size() == 1 && e[0].what == GW::Remove && e[0].object == 0xD3 && g.out.empty());  // nothing granted yet
    CHECK(g.tick(1030).empty());
    CHECK(count_of(g.tick(1021 + Giver::kResendMs), GW::Remove) == 1);  // held back by a menu: again
    g.on_sent(0xD3);
    CHECK(g.tick(1022 + 2 * Giver::kResendMs).empty());
    g.on_object_removed(0xD4, kGoneAsked);  // another one
    CHECK(g.tick(9100).empty() && g.out.empty());
    g.on_object_removed(0xD3, kGoneAsked);
    e = g.tick(9110);
    CHECK(e.size() == 1 && e[0].what == GW::Taken && g.out.size() == 1 && g.out[0] == (Msg{Type::Grant, id}));
    g.out.clear();
    g.on_take(id);  // asked again: the same answer, and nothing removed again
    CHECK(g.tick(9120).empty() && g.out.size() == 1 && g.out[0].type == Type::Grant);
    g.out.clear();
    for (int i = 0; i < 1000; ++i) g.on_take(12345);  // a flood for nothing
    CHECK(g.out.size() == kMaxOut && g.out[0].type == Type::Gone);
    g = Giver(0xABCD);

    // Picked up again before and while the friend asks; asked too late; the reason counts.
    CHECK(g.offer(100, 1, 0xE1, 1000) && g.offer(100, 2, 0xE2, 1000) && g.offer(100, 3, 0xE3, 1000));
    const uint64_t e2 = g.out[1].id;
    g.out.clear();
    g.on_object_removed(0xE1, 0x36);
    CHECK(count_of(g.tick(1001), GW::Withdrawn) == 1 && g.out.size() == 1 && g.out[0].type == Type::Gone);
    g.on_take(e2);
    CHECK(count_of(g.tick(1002), GW::Remove) == 1);
    g.on_sent(0xE2);
    g.on_object_removed(0xE2, 0x36);  // our player was faster
    CHECK(count_of(g.tick(1003), GW::Withdrawn) == 1 && g.out.size() == 2 && g.out[1].type == Type::Gone);
    CHECK(count_of(g.tick(1001 + Giver::kLiveMs), GW::Expired) == 1 && g.ground_works());
    CHECK(g.offer(100, 1, 0xE5, 90000));  // gone for the same reason, but not because of us
    g.on_object_removed(0xE5, kGoneAsked);
    CHECK(count_of(g.tick(90001), GW::Withdrawn) == 1);
    // Our server does not take it off the ground: not given, and no more of them offered.
    g = Giver(0xABCD);
    CHECK(g.offer(100, 1, 0xE4, 5000));
    g.on_take(g.out[0].id);
    CHECK(count_of(g.tick(5001), GW::Remove) == 1);
    g.on_sent(0xE4);
    g.out.clear();
    CHECK(count_of(g.tick(5002 + Giver::kRemoveMs), GW::Stuck) == 1 && !g.ground_works());
    CHECK(g.out.size() == 1 && g.out[0].type == Type::Gone);
    for (size_t i = 0; i < kMaxOffers; ++i) CHECK(g.offer(1, 1, 0, 6000));
    CHECK(!g.offer(1, 1, 0, 6000));
}

void taking() {
    const uint64_t id = uint64_t{0xABCD} << 32 | 1;
    const Msg offer{Type::Offer, id, 100, 3};
    const Bytes request = plain_item(100, 3);
    Taker t;
    const auto ask = [&](const Msg& m, uint32_t now) {  // offered, read, asked for, granted, requested
        CHECK(t.wants(m.id, now));
        t.add(m, now);
        CHECK(!t.press());  // not read yet
        CHECK(count_of(t.tick(now, true), TW::Show) == 1);
        t.out.clear();
        CHECK(t.press() && !t.press() && t.out.size() == 1 && t.out[0] == (Msg{Type::Take, m.id}));
        CHECK(t.tick(now + 1, true).empty());
        t.on_grant(m.id, now + 2);
        CHECK(t.tick(now + 2, false).empty());  // a loading screen
        const auto e = t.tick(now + 3, true);
        CHECK(e.size() == 1 && e[0].what == TW::Create && e[0].key == m.key && e[0].count == m.count);
    };
    ask(offer, 10000);
    t.on_grant(id, 10003);  // twice: nothing
    CHECK(t.tick(10004, true).empty() && !t.press());
    t.on_sent(request);
    t.on_added(added(kOwn + 1, {item_value(9, 100, 3)}), kOwn);  // somebody else's, another kind
    t.on_added(added(kOwn, {item_value(9, 101, 3)}), kOwn);
    CHECK(t.tick(10005, true).empty());
    t.on_added(added(kOwn, {item_value(9, 100, 12)}), kOwn);  // laid on the stack of 9
    CHECK(count_of(t.tick(10006, true), TW::Got) == 1 && t.tick(10007, true).empty());
    CHECK(!t.wants(id, 10008));  // the same offer once more, also after a reconnect
    t.reset();
    CHECK(!t.wants(id, 10009));
    t.on_grant(id, 10010);
    CHECK(t.tick(10011, true).empty());

    // No room: the key tries again without a new grant, until the time is up; the link may go meanwhile.
    const Msg second{Type::Offer, id + 1, 200, 1};
    ask(second, 40000);
    t.on_sent(plain_item(200, 1));
    t.on_refused(0x77);
    auto e = t.tick(40010, true);
    CHECK(e.size() == 1 && e[0].what == TW::Refused && e[0].detail == 0x77);
    CHECK(t.tick(40011, true).empty());  // not by itself
    t.reset();
    CHECK(t.press() && t.out.empty() && count_of(t.tick(40020, true), TW::Create) == 1);
    CHECK(t.tick(40021 + Taker::kSendMs, true).size() == 1);  // held back by a menu and dropped: NotSent
    CHECK(t.press() && count_of(t.tick(46000, true), TW::Create) == 1);
    t.on_sent(plain_item(200, 1));
    t.on_refused(0x77);
    CHECK(count_of(t.tick(46010, true), TW::Refused) == 1);
    CHECK(count_of(t.tick(40003 + kOfferMs, true), TW::Expired) == 1 && !t.press());

    // Sent, and silence: it may exist, so it is never asked for again, and nothing else is accepted.
    ask({Type::Offer, id + 2, 300, 1}, 200000);
    t.on_sent(plain_item(300, 1));
    CHECK(count_of(t.tick(200004 + Taker::kAnswerMs, true), TW::NoAnswer) == 1 && !t.press());
    CHECK(!t.wants(id + 3, 300000));
}

// The key was pressed, and the link breaks before, while and after the thing is taken off the ground.
void reconnecting() {
    Giver g(7);
    Taker t;
    CHECK(g.offer(100, 3, 0xD3, 1000));
    const Msg offer = g.out[0];
    t.add(offer, 1000);
    CHECK(count_of(t.tick(1000, true), TW::Show) == 1 && t.press());
    const auto broken = [&] {  // whatever was on its way is lost; the link says so more than once
        g.reset(), t.reset(), g.reset(), t.reset();
        CHECK(t.out.size() == 1 && t.out[0] == (Msg{Type::Take, offer.id}));
        for (const Msg& m : g.out) CHECK(m == offer && !t.wants(m.id, 1000));  // said again until they ask: they know it
        g.out.clear();
        g.on_take(offer.id);
    };
    broken();
    CHECK(count_of(g.tick(2000), GW::Remove) == 1);
    g.on_sent(0xD3);
    broken();
    g.on_object_removed(0xD3, kGoneAsked);
    broken();
    CHECK(count_of(g.tick(70000), GW::Taken) == 1);
    CHECK(g.tick(80000).empty());
    broken();
    CHECK(g.out.size() == 1 && g.out[0] == (Msg{Type::Grant, offer.id}));  // said again
    t.on_grant(offer.id, 80000), t.on_grant(offer.id, 80001);
    CHECK(count_of(t.tick(80002, true), TW::Create) == 1);
    t.on_sent(plain_item(100, 3)), t.on_added(added(kOwn, {item_value(9, 100, 3)}), kOwn);
    CHECK(count_of(t.tick(80003, true), TW::Got) == 1);
    t.reset();
    CHECK(t.out.empty() && !t.press());
    // The thrower's game was started again: the friend hears that it is gone.
    Giver again(8);
    again.on_take(offer.id);
    CHECK(again.out.size() == 1 && again.out[0] == (Msg{Type::Gone, offer.id}));
    // Thrown just as the link breaks: they never heard of it, so it is offered again, but not what is gone.
    Giver late(9);
    CHECK(late.offer(100, 1, 0, 1000) && late.offer(200, 1, 0xD4, 1000));
    const Msg unheard = late.out[0];
    late.on_object_removed(0xD4, 0x36);  // picked up again
    late.reset(), late.reset();
    CHECK(late.out.size() == 1 && late.out[0] == unheard);
    // What they know already and is only said again is no flood: the one they never heard still gets through.
    Taker busy;
    for (uint64_t id = 1; id <= 5; ++id) {
        CHECK(busy.wants(id, 1000));
        busy.add({Type::Offer, id, 5, 1}, 1000);
    }
    for (uint64_t id = 1; id <= 5; ++id) CHECK(!busy.wants(id, 9000));
    CHECK(busy.wants(6, 9000));
}

// What our own server's answers look like when they come late, early or not at all.
void asking_our_server() {
    Taker t;
    uint64_t id = 0;
    const auto ask = [&](uint32_t key, uint32_t now, bool capped = false) {
        t.add({Type::Offer, ++id, key, 2}, now, capped);
        CHECK(count_of(t.tick(now, true), TW::Show) == 1 && t.press());
        t.on_grant(id, now);
        CHECK(count_of(t.tick(now, true), TW::Create) == 1);
    };
    // Given up on, and then it is seen after all: the key must not make a second one.
    ask(100, 10000);
    CHECK(count_of(t.tick(10001 + Taker::kSendMs, true), TW::NotSent) == 1 && t.press());
    t.on_sent(plain_item(100, 2));
    CHECK(count_of(t.tick(16000, true), TW::Create) == 0 && !t.press());
    t.on_added(added(kOwn, {item_value(9, 100, 2)}), kOwn);
    CHECK(count_of(t.tick(16001, true), TW::Got) == 1);
    // The player picks up the same kind while the request waits, and then our server refuses it.
    ask(200, 30000);
    t.on_added(added(kOwn, {item_value(9, 200, 1)}), kOwn);
    CHECK(t.tick(30001, true).empty());
    t.on_sent(plain_item(200, 2));
    CHECK(t.tick(30002, true).empty());
    t.on_refused(5);
    CHECK(count_of(t.tick(30003, true), TW::Refused) == 1 && t.press());
    CHECK(count_of(t.tick(30004, true), TW::Create) == 1);
    // Such an arrival and no request seen at all: it may be ours, so it is not asked for again.
    t.on_added(added(kOwn, {item_value(9, 200, 2)}), kOwn);
    auto e = t.tick(30005 + Taker::kSendMs, true);
    CHECK(e.size() == 1 && e[0].what == TW::NoAnswer && !e[0].detail && !t.press());
    // They carry all they can of it: our server says nothing. The key tries again, and offers go on.
    ask(300, 60000, true);
    t.on_sent(plain_item(300, 2));
    e = t.tick(60001 + Taker::kAnswerMs, true);
    CHECK(e.size() == 1 && e[0].what == TW::Refused && !e[0].detail && t.wants(99, 76000));
    CHECK(t.press() && count_of(t.tick(76001, true), TW::Create) == 1);
}

// The line on the screen and what the key does are about the same offer.
void lines() {
    Taker t;
    t.add({Type::Offer, 1, 100, 1}, 10000), t.add({Type::Offer, 2, 200, 1}, 10000);
    CHECK(t.tick(10000, true)[0].key == 100 && t.tick(13000, true)[0].key == 200);
    // Picked up again by the thrower: the line about it goes, and the other one's comes back.
    t.on_gone(2);
    CHECK(t.tick(13001, true).empty());  // one line at a time
    auto e = t.tick(16000, true);
    CHECK(e.size() == 1 && e[0].what == TW::Gone && e[0].detail == 1);
    e = t.tick(19000, true);
    CHECK(e.size() == 1 && e[0].what == TW::Show && e[0].key == 100 && e[0].detail == kOfferMs - 9000);
    // Pressed, and never a word from the other side: the player is told.
    CHECK(t.press());
    e = t.tick(10001 + Taker::kAskedMs, true);
    CHECK(e.size() == 1 && e[0].what == TW::Gone && e[0].detail == 1);
    // No room for the older one: that is what the line says, so that is what the key takes.
    t.add({Type::Offer, 3, 300, 1}, 200000);
    CHECK(count_of(t.tick(200000, true), TW::Show) == 1 && t.press());
    t.on_grant(3, 200000);
    t.add({Type::Offer, 4, 400, 1}, 200000);
    CHECK(count_of(t.tick(203000, true), TW::Show) == 1);
    t.on_sent(plain_item(300, 1)), t.on_refused(5);
    CHECK(count_of(t.tick(203001, true), TW::Refused) == 1 && t.press());
    e = t.tick(203002, true);
    CHECK(e.size() == 1 && e[0].what == TW::Create && e[0].key == 300);
    t.on_sent(plain_item(300, 1)), t.on_added(added(kOwn, {item_value(9, 300, 1)}), kOwn);
    e = t.tick(203003, true);
    CHECK(e.size() == 1 && e[0].what == TW::Got);  // not overwritten at once by the next offer
    CHECK(count_of(t.tick(206003, true), TW::Show) == 1 && t.press() && t.out.back().id == 4);
    // Two of three asked for, one of them gone: the line that comes back is the third's.
    Taker three;
    for (uint32_t i = 1; i <= 3; ++i) {
        three.add({Type::Offer, i, i * 100, 1}, 10000);
        CHECK(count_of(three.tick(7000 + i * 3000, true), TW::Show) == 1);
    }
    CHECK(three.press() && three.press());
    three.on_gone(2);
    CHECK(count_of(three.tick(16001, true), TW::Gone) == 1);
    e = three.tick(19001, true);
    CHECK(e.size() == 1 && e[0].what == TW::Show && e[0].key == 100);
    // We threw something ourselves meanwhile, and the line about that covers theirs: theirs comes back, once.
    Taker covered;
    covered.add({Type::Offer, 1, 100, 1}, 10000);
    CHECK(count_of(covered.tick(10000, true), TW::Show) == 1);
    covered.covered(11000);
    CHECK(covered.tick(10999 + Taker::kNoticeMs, true).empty());
    e = covered.tick(11000 + Taker::kNoticeMs, true);
    CHECK(e.size() == 1 && e[0].what == TW::Show && e[0].detail == kOfferMs - 1000 - Taker::kNoticeMs);
    CHECK(covered.tick(18000, true).empty() && covered.press());
    covered.covered(18000);
    CHECK(covered.tick(22000, true).empty());  // asked for already: nothing to tell
}

void hostile_peer() {
    Taker two;  // two at once: one line now, the other when the first could be read
    two.add({Type::Offer, 1, 5, 1}, 50000), two.add({Type::Offer, 2, 6, 1}, 50000);
    CHECK(count_of(two.tick(50000, true), TW::Show) == 1 && two.tick(50000 + Taker::kNoticeMs - 1, true).empty());
    CHECK(count_of(two.tick(50000 + Taker::kNoticeMs, true), TW::Show) == 1);
    CHECK(two.press() && two.out.back().id == 2 && two.press() && two.out.back().id == 1 && !two.press());
    Taker t;
    uint32_t shown = 0, looked_at = 0, created = 0;
    uint64_t id = 0;
    for (uint32_t now = 100000; now < 700000; now += 10) {  // ten minutes, everything it can send
        ++id;
        if (t.wants(id, now)) ++looked_at, t.add({Type::Offer, id, 5, 1}, now);
        t.on_grant(id, now);  // never asked for
        if (id % 7 == 0) t.on_gone(id - 3);
        const auto e = t.tick(now, true);
        for (const auto& x : e) shown += x.what == TW::Show || x.detail;
        created += static_cast<uint32_t>(count_of(e, TW::Create));
    }
    CHECK(created == 0 && t.out.empty());
    CHECK(shown <= 600000 / Taker::kNoticeMs + 1 && looked_at <= 61 * kMaxOffers);
}

// Two games and a link that loses, repeats and reorders messages, reconnects and restarts: an item
// is made at most once, and only when its own is gone from the thrower's game.
void two_games() {
    uint32_t seed = 1;
    const auto rnd = [&](uint32_t n) { return (seed = seed * 1664525 + 1013904223, seed >> 8) % n; };
    int given = 0;
    for (int run = 0; run < 400; ++run) {
        const bool clean = run % 4 == 0;
        uint32_t run_no = 0x1000u + static_cast<uint32_t>(run) * 16;
        Giver g(run_no);
        Taker t;
        std::map<uint64_t, uint32_t> object_of;       // offer -> the object it lay as
        std::map<uint32_t, int> on_ground, given_up;  // object -> there / removed because we asked
        std::map<uint32_t, int> made;                 // kind (one per throw here) -> times created
        std::map<uint32_t, uint32_t> object_of_kind;
        std::vector<Msg> to_taker, to_giver;
        uint32_t kinds = 0, creating = 0, removing = 0, now = 1000;
        for (int step = 0; step < 3000; ++step) {
            now += 20 + rnd(60);
            if (rnd(150) == 0 && kinds < 40) {
                const uint32_t object = 0xD000 + ++kinds;
                if (g.offer(kinds, 1, object, now)) on_ground[object] = 1, object_of_kind[kinds] = object;
            }
            if (rnd(400) == 0) {  // our player picks something up again
                for (auto& [object, there] : on_ground) {
                    if (there) {
                        there = 0, g.on_object_removed(object, 0x36);
                        break;
                    }
                }
            }
            for (const auto& e : g.tick(now)) {
                if (e.what == GW::Remove) removing = e.object;
            }
            if (removing && rnd(3) == 0) {
                if (clean || rnd(8)) g.on_sent(removing);
                if (on_ground[removing] && (clean || rnd(6))) {
                    on_ground[removing] = 0, given_up[removing] = 1;
                    g.on_object_removed(removing, kGoneAsked);
                }
                removing = 0;
            }
            if (rnd(20) == 0) t.press();
            for (const auto& e : t.tick(now, rnd(10) != 0)) {
                if (e.what == TW::Create) creating = e.key;
            }
            if (creating && rnd(3) == 0) {
                if (clean || rnd(5)) {  // else: dropped before it was posted
                    t.on_sent(plain_item(creating, 1));
                    if (clean || rnd(3)) {
                        ++made[creating];
                        if (clean || rnd(8)) t.on_added(added(kOwn, {item_value(7, creating, 1)}), kOwn);
                    } else {
                        t.on_refused(1);
                    }
                }
                creating = 0;
            }
            for (auto [out, wire] : {std::pair{&g.out, &to_taker}, std::pair{&t.out, &to_giver}}) {
                for (; !out->empty(); out->pop_front()) {
                    if (!clean && rnd(6) == 0) continue;
                    wire->push_back(out->front());
                    if (!clean && rnd(6) == 0) wire->push_back(out->front());
                }
            }
            const auto next = [&](std::vector<Msg>& wire) {
                const size_t i = clean ? 0 : rnd(static_cast<uint32_t>(wire.size()));
                const Msg m = *decode(encode(wire[i]));
                if (clean || rnd(4)) wire.erase(wire.begin() + static_cast<ptrdiff_t>(i));  // else it comes again
                return m;
            };
            if (!to_taker.empty() && rnd(2)) {
                const Msg m = next(to_taker);
                if (m.type == Type::Offer && t.wants(m.id, now)) t.add(m, now);
                if (m.type == Type::Grant) t.on_grant(m.id, now);
                if (m.type == Type::Gone) t.on_gone(m.id);
            }
            if (!to_giver.empty() && rnd(2)) g.on_take(next(to_giver).id);
            if (!clean && rnd(700) == 0) g.reset(), t.reset();           // reconnected: old messages still about
            if (!clean && rnd(1500) == 0) g = Giver(++run_no), removing = 0;  // the thrower's game started again
        }
        for (const auto& [kind, times] : made) {
            CHECK(times == 1 && given_up[object_of_kind[kind]] == 1);
            given += times;
        }
        if (clean && run == 0) CHECK(!made.empty());
    }
    CHECK(given > 400);  // and it does work
}

}  // namespace item_test

void test_item_offer() {
    item_test::messages();
    item_test::what_can_be_given();
    item_test::records();
    item_test::gear();
    item_test::throwing();
    item_test::giving();
    item_test::taking();
    item_test::reconnecting();
    item_test::asking_our_server();
    item_test::lines();
    item_test::hostile_peer();
    item_test::two_games();
}
