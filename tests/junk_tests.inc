// Junk from the network: every parser and handler of what the other player or the relay sends that the unit tests
// can reach, fed truncated, padded, bit-flipped, extreme (NaN, infinity, huge) and random bytes, wrong counts, and
// messages repeated and out of order. Fixed seed: the same bytes every run. Under AddressSanitizer
// (-DCDMP_ASAN=ON) a read past the end fails too: every input is a buffer of exactly its own size.
// The link's own handlers (coop.cpp) get theirs in coop_link_tests.cpp. Included by tests.cpp.

namespace junk {

using Bytes = std::vector<uint8_t>;

uint32_t g_seed = 0x2545F491;
uint32_t rnd() {
    g_seed ^= g_seed << 13, g_seed ^= g_seed >> 17, g_seed ^= g_seed << 5;
    return g_seed;
}
uint32_t below(uint32_t n) { return rnd() % n; }
Bytes noise(size_t n) {
    Bytes b(n);
    for (auto& c : b) c = static_cast<uint8_t>(rnd());
    return b;
}

// `f` gets manglings of `good`, each in a buffer of exactly its size.
template <class F>
void mangle(const Bytes& good, F f) {
    const size_t step = good.size() / 300 + 1;
    for (size_t n = 0; n <= good.size(); n += n < 64 ? 1 : step) f(Bytes(good.begin(), good.begin() + n));
    for (int i = 0; i < 30; ++i) {
        Bytes b(good.size() + 1 + below(64));
        std::copy(good.begin(), good.end(), b.begin());
        for (size_t at = good.size(); at < b.size(); ++at) b[at] = static_cast<uint8_t>(rnd());
        f(b);
    }
    // NaN, infinity, FLT_MAX, +-1e30, and the integers that break lengths and counts, at every place.
    static constexpr uint32_t kBad[] = {0,          1,          0xFF,       0xFFFF,     0x10000,    0x7FFFFFFF, 0x80000000,
                                        0xFFFFFFFF, 0x7FC00000, 0x7F800000, 0x7F7FFFFF, 0x7149F2CA, 0xF149F2CA};
    for (size_t at = 0; at < good.size(); at += step) {
        for (const uint32_t v : kBad) {
            Bytes b = good;
            std::memcpy(b.data() + at, &v, std::min<size_t>(4, b.size() - at));
            f(b);
        }
    }
    for (int i = 0; i < 1000 && !good.empty(); ++i) {
        Bytes b = good;
        for (int k = 1 + below(8); k; --k) b[below(static_cast<uint32_t>(b.size()))] = static_cast<uint8_t>(rnd());
        f(b);
    }
    for (int i = 0; i < 300; ++i) f(noise(below(static_cast<uint32_t>(2 * good.size() + 64))));
}

bool in_world(const proto::Vec3& v) {
    return std::fabs(v.x) <= proto::kMaxWorldCoord && std::fabs(v.z) <= proto::kMaxWorldCoord &&
           std::fabs(v.y) <= proto::kMaxWorldHeight;
}
bool finite(const float* f, size_t n) { return std::all_of(f, f + n, [](float v) { return std::isfinite(v); }); }

proto::SpawnInfo spawn_info() {
    proto::SpawnInfo s;
    s.generation = 1, s.user_key = 2, s.player_key = 3, s.body_key = 4;
    s.pos = {-10284.0f, 640.0f, -3383.0f};
    s.user = noise(300), s.body = noise(300), s.equip = noise(15);
    s.horse_key = 5, s.horse_pos = s.pos, s.horse = noise(300);
    return s;
}

// One of everything a session can be sent.
std::vector<Bytes> datagrams() {
    proto::PlayerState st;
    st.pos = {100, 200, 300};
    st.health = 50, st.health_max = 100;
    proto::RelData rel;
    rel.stream = 1, rel.msg_id = 1, rel.kind = proto::RelKind::Chat, rel.chunk = noise(40);
    std::vector<Bytes> out;
    for (proto::Body b : {proto::Body{proto::Hello{"Friend", 1, 77}}, proto::Body{proto::Welcome{"Friend", 77, 1}},
                          proto::Body{proto::Bye{}}, proto::Body{proto::Ping{5}}, proto::Body{proto::Pong{5}},
                          proto::Body{st}, proto::Body{proto::GameEvent{proto::EventKind::Move, noise(514)}},
                          proto::Body{rel}, proto::Body{proto::RelAck{1, 0}}, proto::Body{proto::Refused{}}}) {
        out.push_back(proto::encode(make(std::move(b))));
    }
    return out;
}

}  // namespace junk

void test_junk_protocol() {
    using namespace junk;
    const auto packets = datagrams();
    for (const Bytes& good : packets) {
        CHECK(proto::decode(good));
        mangle(good, [](const Bytes& b) {
            const auto p = proto::decode(b);
            if (!p) return;
            if (const auto* s = std::get_if<proto::PlayerState>(&p->body)) CHECK(in_world(s->pos));
            if (const auto* e = std::get_if<proto::GameEvent>(&p->body)) CHECK(e->payload.size() <= proto::kMaxEventPayload);
            if (const auto* d = std::get_if<proto::RelData>(&p->body)) {
                CHECK(d->chunk.size() <= proto::kRelChunk && d->index < d->count && d->count <= 239);
            }
            if (const auto* h = std::get_if<proto::Hello>(&p->body)) CHECK(h->name.size() <= proto::kMaxNameLen);
        });
    }
    // Whole sessions, both roles, connected, lost and connected again under it.
    for (const auto role : {ClientSession::Role::Initiator, ClientSession::Role::Responder}) {
        size_t replies = 0;
        ClientSession s("us", 1, [&](const Bytes& b) { replies += !b.empty(); }, {}, role);
        s.set_game_handlers([](const proto::GameEvent& e, uint32_t) { CHECK(e.payload.size() <= proto::kMaxEventPayload); },
                            [](const ReliableChannel::Message& m, uint32_t) { CHECK(m.bytes.size() <= 239 * proto::kRelChunk); });
        uint32_t now = 1000;
        for (const Bytes& good : packets) {
            mangle(good, [&](const Bytes& b) {
                s.on_datagram(b, now += 7, below(3));
                if (below(50) == 0) s.tick(now);
                if (below(100) == 0) s.on_datagram(packets[below(2)], now);  // a Hello or a Welcome: connected again
            });
        }
        CHECK(replies > 0);
    }
    // The bigger messages inside the reliable ones.
    const Bytes spawn = proto::encode_spawn(spawn_info());
    CHECK(proto::decode_spawn(spawn));
    mangle(spawn, [](const Bytes& b) {
        const auto s = proto::decode_spawn(b);
        if (!s) return;
        CHECK(in_world(s->pos) && in_world(s->horse_pos));
        CHECK(s->user.size() >= 256 && s->body.size() >= 256 && s->equip.size() <= 0xFFFF);
    });
    for (int field = 0; field < 2; ++field) {
        for (const float bad : {1e30f, std::numeric_limits<float>::quiet_NaN(), -2e6f}) {
            auto s = spawn_info();
            (field ? s.horse_pos : s.pos).x = bad;
            CHECK(!proto::decode_spawn(proto::encode_spawn(s)));
        }
    }
    const Bytes pet = proto::encode_pet({1, 2, 3, {4, 5, 6}, noise(300)});
    CHECK(proto::decode_pet(pet));
    mangle(pet, [](const Bytes& b) {
        if (const auto p = proto::decode_pet(b)) CHECK(in_world(p->pos));
    });
    proto::EnemyZoneMsg zone;
    zone.flags = proto::EnemyZoneMsg::kOn | proto::EnemyZoneMsg::kAnswer;
    zone.factions = {1, 2, 3};
    const Bytes zb = proto::encode_enemy_zone(zone);
    CHECK(proto::decode_enemy_zone(zb));
    mangle(zb, [](const Bytes& b) {
        if (const auto z = proto::decode_enemy_zone(b)) {
            CHECK(z->radius_m >= proto::kMinZoneRadius && z->radius_m <= proto::kMaxZoneRadius);
            CHECK(z->factions.size() <= proto::kMaxZoneFactions);
        }
    });
}

void test_junk_reliable() {
    using namespace junk;
    size_t acks = 0, delivered = 0;
    ReliableChannel ch([&](proto::Body b) { acks += std::holds_alternative<proto::RelAck>(b); });
    uint32_t stream = 1, base = 1, now = 0;
    for (int i = 0; i < 60000; ++i) {
        // What decode lets through, in any order: repeated, far ahead, old streams, counts that change midway.
        if (below(5000) == 0) base = ++stream;  // the sender started again
        proto::RelData d;
        d.stream = below(2000) ? stream : below(2) ? 1 + below(stream) : rnd();
        d.msg_id = below(20) ? base + below(8) : below(2) ? rnd() : base + below(5000);
        d.count = static_cast<uint16_t>(below(4) ? 1 + below(3) : 1 + below(239));
        d.index = static_cast<uint16_t>(below(d.count));
        d.kind = static_cast<proto::RelKind>(1 + below(255));
        d.chunk = noise(below(10) ? below(32) : below(proto::kRelChunk + 1));
        for (const auto& m : ch.on_data(d)) {
            ++delivered;
            CHECK(m.bytes.size() <= 239 * proto::kRelChunk);
        }
        if (below(40) == 0) ch.on_ack({rnd(), static_cast<uint16_t>(rnd())});
        if (below(200) == 0) ch.send(proto::RelKind::Chat, noise(below(3000)), now);
        if (below(100) == 0) ch.on_ack({below(64), static_cast<uint16_t>(below(3))});
        if (below(100) == 0) ch.tick(now += 300);
        if (below(3000) == 0) ch.reset();
        base += below(8) == 0;
    }
    CHECK(delivered > 0 && acks > 0);
    // A peer that starts many messages and ends none holds no more than the budget.
    ReliableChannel hog([](proto::Body) {});
    proto::RelData d;
    d.stream = 1, d.count = 239, d.chunk = noise(proto::kRelChunk);
    for (uint32_t id = 1; id < 3000; ++id) {
        for (d.index = 0; d.index < 100; ++d.index) {
            d.msg_id = id;
            CHECK(hog.on_data(d).empty());
        }
    }
    CHECK(hog.refused() > 0);
}

void test_junk_relay() {
    using namespace junk;
    namespace r = net::relay;
    // The relay's own reading of what anybody sends it.
    r::RelayCore core(1, 2);
    std::vector<r::RelayCore::Out> out;
    net::RoomId rooms[5] = {};
    for (uint8_t i = 0; i < 5; ++i) rooms[i][0] = i + 1;
    uint32_t now = 1000;
    for (int i = 0; i < 100000; ++i) {
        const net::Endpoint from{1 + below(12), static_cast<uint16_t>(1000 + below(3))};
        const net::RoomId& room = rooms[below(5)];
        const uint8_t version = below(2) ? r::kVersion : r::kVersionRooms;
        Bytes b;
        switch (below(6)) {
            case 0: b = r::encode_join(room, below(2) ? r::Role::Host : r::Role::Guest); break;
            case 1:
                b = r::encode_join_v2(room, below(2) ? r::Role::Host : r::Role::Guest, static_cast<uint8_t>(rnd()),
                                      below(2) ? core.token_for(from, room) : rnd());
                break;
            case 2: b = r::encode(r::Type::Data, room, noise(below(4) ? below(40) : below(r::kMaxPayload + 1)), version); break;
            case 3: b = r::encode_kick(room, static_cast<uint8_t>(below(6)), static_cast<uint16_t>(rnd())); break;
            case 4: b = r::encode(r::Type::Leave, room, {}, version); break;
            default: b = r::encode(static_cast<r::Type>(rnd()), room, noise(below(80)), version); break;
        }
        if (below(8) == 0 && !b.empty()) b[below(static_cast<uint32_t>(b.size()))] = static_cast<uint8_t>(rnd());
        if (below(16) == 0) b.resize(below(static_cast<uint32_t>(b.size() + 1)));
        const Bytes exact(b.begin(), b.end());
        core.on_datagram(from, exact, now += below(20), out);
        for (const auto& o : out) CHECK(o.bytes.size() <= r::kHeader + r::kMaxPayload);
        out.clear();
        if (below(500) == 0) core.expire(now += below(20000), out), out.clear();
        CHECK(core.rooms() <= 12 * 3);  // no more than one per address and port that asks
    }
    core.expire(now + 100000, out);
    CHECK(core.rooms() == 0 && core.waiting_rooms() == 0 && core.logged_rooms() == 0);
    // A room closed by its host leaving, after somebody else was refused as its host: nothing of it stays.
    const net::Endpoint h1{100, 1}, h2{101, 1};
    for (uint8_t i = 0; i < 100; ++i) {
        net::RoomId id{};
        id[1] = i + 1;
        core.on_datagram(h1, r::encode_join(id, r::Role::Host), now += 200000, out);
        core.on_datagram(h2, r::encode_join(id, r::Role::Host), now, out);
        core.on_datagram(h1, r::encode(r::Type::Leave, id), now, out);
    }
    CHECK(core.rooms() == 0 && core.logged_rooms() == 0);

    // What a game reads of the relay's answers.
    uint8_t ack[13] = {0, 1, 3, 3, 1, 2, 3, 4, 5, 6, 7, 8, 1};
    mangle(Bytes(ack, ack + sizeof ack), [](const Bytes& b) {
        r::parse_join_ack_v2(b);
        if (const auto p = r::parse_peer_v2(b)) CHECK(p->slot < r::kSlots);
        r::decode(b);
    });

    // A transport against a relay that answers with junk, and with sealed junk of its partner's.
    CHECK(net::startup());
    for (const bool host : {true, false}) {
        net::UdpSocket fake;
        CHECK(fake.open(0, true));
        const std::string code = net::generate_room_code();
        const auto secrets = net::derive_room_secrets(code);
        net::RoomCipher partner;
        CHECK(partner.init(secrets, host ? net::RoomCipher::Direction::GuestToHost : net::RoomCipher::Direction::HostToGuest));
        net::RelayTransport t;
        CHECK(t.open(net::Endpoint::loopback(fake.local_port()), code, host));
        t.poll(1);
        net::Endpoint them;
        Bytes raw(2048);
        CHECK(fake.recv_from(them, raw, 1000).has_value());
        Bytes buf(64);  // smaller than a datagram on purpose
        uint32_t ms = 1;
        size_t got = 0;
        const auto deliver = [&](const Bytes& b) {
            fake.send_to(them, b);
            net::PeerAddr from;
            const auto n = t.recv(from, buf, 0);  // no waiting: loopback has it there, or the next call does
            if (n) ++got;
            CHECK(!n || *n <= buf.size());
            if (below(20) == 0) t.poll(ms += 700);
            CHECK((t.slot() < r::kSlots || t.slot() == r::kNoSlot) && t.max_guests() <= r::kMaxGuests);
            t.status();
            t.take_slot_events();
        };
        for (const uint8_t version : {r::kVersionRooms, r::kVersion}) {
            const uint8_t peer[3] = {1, 1, 3};
            Bytes sealed;
            CHECK(partner.seal(noise(40), sealed));
            Bytes fwd;
            if (version == r::kVersionRooms) fwd.push_back(host ? 1 : r::kHostSlot);
            fwd.insert(fwd.end(), sealed.begin(), sealed.end());
            const std::vector<Bytes> frames = {
                r::encode(r::Type::JoinAck, secrets.room_id, ack, version),
                r::encode(r::Type::Peer, secrets.room_id, peer, version),
                r::encode(r::Type::Forward, secrets.room_id, fwd, version),
            };
            Bytes wrong_cap(ack, ack + sizeof ack);
            wrong_cap[3] = 200;
            deliver(r::encode(r::Type::JoinAck, secrets.room_id, wrong_cap, version));
            for (const Bytes& good : frames) deliver(good);
            for (int i = 0; i < 700; ++i) {
                Bytes b = frames[below(3)];
                if (below(3) == 0) b.resize(below(static_cast<uint32_t>(b.size() + 1)));
                for (int k = below(4); k && !b.empty(); --k) b[below(static_cast<uint32_t>(b.size()))] = static_cast<uint8_t>(rnd());
                deliver(b);
            }
            t.retry_again();
        }
        CHECK(got > 0);
        t.leave();

        // Sealed bytes that are not ours: never opened, never over the end.
        net::RoomCipher us;
        CHECK(us.init(secrets, host ? net::RoomCipher::Direction::HostToGuest : net::RoomCipher::Direction::GuestToHost));
        Bytes sealed;
        CHECK(partner.seal(noise(40), sealed));
        mangle(sealed, [&](const Bytes& b) {
            Bytes small(16), big(256);
            CHECK(!us.open(b, small) || b.size() <= net::RoomCipher::kOverhead + small.size());
            us.open(b, big);
        });
    }
}

// The messages that ride inside reliable ones and events, each with its own parser, and what takes them in.
void test_junk_payloads() {
    using namespace junk;
    uint32_t now = 1000;

    std::vector<proto::GameEvent> evs;
    enemy_pos::append(evs, {0xB0100001, 5, {100, 200, 300, 0, 0, 0, 1}});
    enemy_pos::append(evs, {0xB0100002, 6, {101, 200, 300, 0, 0, 0, 1}});
    mangle(evs[0].payload, [](const Bytes& b) { CHECK(enemy_pos::decode(b).size() <= b.size() / proto::kEnemyPosEventSize); });

    mangle(enemy_twin::encode({0xB0100001, uint64_t{'S'} << 56 | 5, true}), [](const Bytes& b) { enemy_twin::decode(b); });

    people::List people_list{true, {{uint64_t{'S'} << 56 | 1, 2, 3, {4, 5, 6}, false}, {uint64_t{'Q'} << 56 | 2, 3, 4, {5, 6, 7}, false}}};
    CHECK(people::decode(people::encode(people_list)));
    mangle(people::encode(people_list), [](const Bytes& b) {
        if (const auto l = people::decode(b)) {
            CHECK(l->apart.size() <= people::kMaxApart);
            for (const auto& s : l->apart) CHECK(std::isfinite(s.place.x) && std::isfinite(s.place.y) && std::isfinite(s.place.z));
        }
    });

    // Riders and archers both worlds have: what they tell, into a book that has some of its own.
    struct Stub {
        pairs::Book::Near near_of(uint32_t) { return {true, true}; }
        bool hurt(uint32_t, int64_t x1000) {
            CHECK(x1000 >= -1000 && x1000 <= pairs::kMaxDealt);
            return true;
        }
        bool finish(uint32_t) { return true; }
        void tell(const std::string&, const std::string&) {}
    } game;
    pairs::Book book;
    for (uint32_t k = 1; k <= 3; ++k) book.on_load(k, {k, nullptr, "x"}), book.on_hp(k, 5'000'000, 6'000'000, false);
    mangle(pairs::encode({{1, 1, 4000, false}, {2, 1, 0, true}}), [&](const Bytes& b) {
        book.on_message(b);
        book.step(now += 100, true, game);
        book.report();
        if (below(50) == 0) book.on_hp(1 + below(3), below(2) * 5000, 6'000'000, true);
    });

    boss::Report rep;
    rep.stage = 10, rep.variant = 20, rep.fight = 1, rep.dealt = 0.5, rep.hp = 0.5, rep.name = "Boss";
    boss::Fights fights(7);
    fights.on_kept(1, 20);
    fights.on_sequence(10, now);
    fights.on_found(1, 10, 20, 0, "Boss", now);
    fights.on_hp(1, 90'000, 100'000, true, now);
    fights.on_receipt(1, 10'000, now);
    CHECK(boss::decode(boss::encode({rep})));
    mangle(boss::encode({rep, rep}), [&](const Bytes& b) {
        if (auto list = boss::decode(b)) fights.on_message(std::move(*list), now);
        for (const auto& o : fights.step(true, now += 40)) CHECK(o.hp >= 0);
        fights.fight_until();
    });

    story::Step step{1, 1, story::Kind::Branch, 100, 200, 3, 1};
    CHECK(story::decode(story::encode(step)));
    story::Guest guest;
    story::Stages stages;
    mangle(story::encode(step), [&](const Bytes& b) {
        if (const auto s = story::decode(b)) guest.on_step(*s);
        guest.tick(stages, nullptr, now += 30);
    });
    for (int i = 0; i < 20000; ++i) {  // many steps of one run, in any order and again
        step.seq = 1 + below(600), step.key = 1 + below(40), step.number = below(8), step.over = below(10) == 0;
        step.kind = below(2) ? story::Kind::Branch : story::Kind::Event;
        step.run = below(5000) ? 1 : 2;
        guest.on_step(step);
        if (below(10) == 0) guest.tick(stages, nullptr, now += 500);
    }

    // Items given: their words, and both sides' books.
    item_offer::Giver giver(5);
    item_offer::Taker taker;
    giver.offer(100, 2, 0x80000001, now);
    for (const auto type : {item_offer::Type::Offer, item_offer::Type::Take, item_offer::Type::Grant, item_offer::Type::Gone}) {
        mangle(item_offer::encode({type, uint64_t{5} << 32 | 1, 100, 2}), [&](const Bytes& b) {
            const auto m = item_offer::decode(b);
            if (!m) return;
            if (m->type == item_offer::Type::Offer && taker.wants(m->id, now)) taker.add(*m, now);
            if (m->type == item_offer::Type::Take) giver.on_take(m->id);
            if (m->type == item_offer::Type::Grant) taker.on_grant(m->id, now);
            if (m->type == item_offer::Type::Gone) taker.on_gone(m->id);
            if (below(10) == 0) taker.press();
            taker.tick(now += 100, true);
            giver.tick(now);
            CHECK(giver.out.size() < 10000 && taker.out.size() < 10000);
        });
    }

    mangle(quick_chat::encode({quick_chat::Kind::Ping, 0, {1, 2, 3}}), [](const Bytes& b) {
        if (const auto m = quick_chat::decode(b)) CHECK(std::isfinite(m->pos.x) && std::isfinite(m->pos.y) && std::isfinite(m->pos.z));
    });
    mangle(revive::encode({revive::Type::Revive, 3}), [](const Bytes& b) { revive::decode(b); });
    mangle(minigames::encode({minigames::Type::DuelHit, 1, 2, 3000, 1.0f}), [](const Bytes& b) {
        const auto m = minigames::decode(b);
        CHECK(!m || m->type != minigames::Type::HideFound || std::isfinite(m->f));
    });

    WeatherEvent weather;
    weather.seq = 1;
    for (size_t i = 0; i < kWeatherFields; ++i) weather.weather[i] = kWeatherRange[i].max;
    WeatherFollow follow;
    CHECK(WeatherEvent::decode(weather.encode()));
    mangle(weather.encode(), [&](const Bytes& b) {
        follow.take(b, proto::Vec3{}, now += 600);
        if (const auto w = follow.step(Weather{}, false, 0.5f, now)) {
            for (size_t i = 0; i < kWeatherFields; ++i) CHECK(std::isfinite((*w)[i]));
        }
    });

    mangle(PeerLoadWatch::encode(true), [](const Bytes& b) { PeerLoadWatch::decode(b); });
    mangle(PlayerPlace::encode({100, true}), [](const Bytes& b) {
        if (const auto p = PlayerPlace::decode(b)) CHECK(p->area <= PlayerPlace::kMaxArea || p->area == PlayerPlace::kOnTheWay);
    });
    ShareGate gate;
    mangle(Bytes{3}, [&](const Bytes& b) { gate.on_message(b); });

    EquipState equip;
    Bytes change(9 + 6 * 3);
    change[9 + 4] = 1, change[9 + 10] = 2;
    mangle(change, [&](const Bytes& b) {
        equip.apply(b);
        CHECK(equip.removals().size() <= EquipState::kMaxSlot + 1 && equip.puts().size() <= EquipState::kMaxSlot + 1);
    });

    TrafficStats traffic;
    for (const Bytes& good : datagrams()) {
        mangle(good, [&](const Bytes& b) { traffic.add(below(2) == 0, b, now += 5); });
    }
    traffic.tick(now + 60000);
}

// The game's own messages that the other side sends and our game is given: blows, shots, buffs, movement.
void test_junk_game_messages() {
    using namespace junk;
    using namespace hit_batch;

    // A blow on us with its reaction.
    Bytes ata(kAtaAccessor + accessor_size(1));
    ata[kAtaAccessor] = 1;
    CHECK(is_attack_target(ata.data(), ata.size()));
    Bytes ev(kPlayerHitHead, 0);
    put_reaction(ev, {ata, Bytes(kAarSize), Bytes(kBuffSize)});
    CHECK(read_reaction(ev));
    mangle(ev, [](const Bytes& b) {
        if (const auto r = read_reaction(b)) CHECK(is_attack_target(r->ata.data(), r->ata.size()));
    });
    mangle(ata, [](const Bytes& b) {
        Bytes m = b;
        place_hit(m, {1, 2, 3});
        aim(m, {0, 0, 0}, {3, 0, 4}, proto::Quat{});
        portable_ata(b.data(), b.size());
        finisher_target(b.data(), b.size(), 7);
        frame_head(b.data(), b.size());
        CHECK(m.size() == b.size());
    });

    Bytes buff(kBuffSize);
    put(buff, kBuffId, uint32_t{1104}), put(buff, kBuffId2, uint32_t{1104});
    put(buff, 0, uint32_t{9}), put(buff, kBuffHolder, uint32_t{9}), put(buff, kBuffInstance, uint32_t{1});
    put(buff, 0x0C, uint32_t{1});
    buff[0x38] = 1;
    Bytes clean = buff;
    CHECK(clean_knock_buff(clean, 9));
    mangle(buff, [](const Bytes& b) {
        Bytes m = b;
        if (clean_knock_buff(m, 9)) CHECK(m.size() == kBuffSize);
        Bytes aar(kAarSize), copy = b;
        portable_stagger(aar, copy);
        restriction_source(b.data(), b.size());
    });

    // A shot, its removal, a buff and an element, each naming their sender's actors: nothing with a number that is
    // no number gets through, nor one far outside the world.
    const uint32_t owner = 0xA0100001, as = 0xA010F001;
    const auto check_floats = [](Bytes good, size_t at, const std::function<std::optional<Bytes>(const Bytes&)>& clean_it) {
        CHECK(clean_it(good));
        mangle(good, [&](const Bytes& b) { clean_it(b); });
        for (const float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1e30f, -1e30f}) {
            Bytes b = good;
            std::memcpy(b.data() + at, &bad, 4);
            CHECK(!clean_it(b));
        }
    };
    Bytes gone(fx::kGoneSize);
    fx::put(gone, 0, owner), fx::put(gone, fx::kGoneOwner, owner);
    check_floats(gone, 0x0C, [&](const Bytes& b) { return fx::clean_shot(fx::kOpRemoveProjectile, b, owner, as); });
    for (const auto& shape : fx::kShapes) {
        Bytes shot(shape.size);
        fx::put(shot, 0, owner), fx::put(shot, fx::kShotOwner, owner);
        fx::put(shot, fx::kShotInfo, uint32_t{shape.arrow ? 5u : 0u});
        shot[fx::kShotShape] = shape.shape;
        check_floats(shot, 0x35, [&](const Bytes& b) { return fx::clean_shot(fx::kOpCreateProjectile, b, owner, as); });
    }
    Bytes fx_buff(77);
    fx::put(fx_buff, 0, owner);
    check_floats(fx_buff, 0x29, [&](const Bytes& b) { return fx::clean_buff(b, as, 1000, 5'000'000); });
    Bytes element(118);
    fx::put(element, 0, owner);
    element[fx::kElementNow] = 1;
    check_floats(element, 0x1A, [&](const Bytes& b) { return fx::clean_element(b, owner, as); });
    Bytes rope(fx::kRopeSize);
    mangle(rope, [](const Bytes& b) {
        const float world[3] = {1, 2, 3};
        if (fx::rope_needs_place(b)) CHECK(fx::rope_at(b, world).size() == b.size());
    });

    // Movement: a Move (MoveData at 0) and an action (at 0x8A).
    for (const size_t base : {size_t{0}, size_t{0x8A}}) {
        Bytes move(base + move_parent::kEnd);
        mangle(move, [&](const Bytes& b) {
            Bytes m = b;
            const float pos[3] = {500, 100, 500}, rot[4] = {0, 0, 0, 1};
            float p[3], q[4];
            move_parent::world_pos(m, base);
            move_parent::flatten(m, base, pos);
            move_parent::fix_origin(m, base, pos);
            move_parent::place(m, base, pos, rot);
            move_parent::move_to(m, pos, rot);
            move_parent::has_parent(m, base);
            move_parent::world_at(m);
            enemy_copy::shown(m, base, p, q);
            enemy_copy::show(m, base, pos, rot);
            CHECK(m.size() == b.size());
        });
    }
}

// Loads of the game: what a copy of the other player, their pet or their enemies is made of.
void test_junk_loads() {
    using namespace junk;
    using namespace enemy_load;
    const auto probe = [](const Bytes& b) {
        read_head(b);
        name(b);
        last_transform(b);
        parse_tail(b);
        parse_tail_at(b);
        origin(b);
        if (const auto at = origin_at(b)) CHECK(at->t0 <= b.size());
        zone_check(b, {});
        from_quest_stage(b);
        spawn_identity(b);
        find_party(b, 0xA0100001);
        enemy_twin::spawn_of(b);
        enemy_twin::own_spawn(b);
        people::spawn_of(b);
        people::alone(b);
        people::why_not(b);
        boss::stage_of(b);
        boss::found_stage(b);
        net::load_records::record_chain(b);
        Bytes m = b;
        strip_docked(m);
        CHECK(m.size() <= b.size());
        cut_ties(m, {0xB0100223, 7});
        CHECK(m.size() <= b.size());
        float pos[3];
        if (const auto t = load_transform::find(b)) load_transform::read_pos(b, t->pos_from_end, pos);
    };
    LoadSpec spec;
    spec.hierarchy = {0xB0100001}, spec.parent = 0xB0100002, spec.children = {0xB0100003, 0xB0100004}, spec.b4090 = true;
    mangle(make_load(spec), probe);
    mangle(bandit_load(), probe);

    // The other player's character and pet, patched before our game gets them.
    Bytes user = noise(300), body(600);
    const uint64_t number = character_no::kClassic;
    std::memcpy(user.data() + character_no::kFirstAt, &number, 8);
    std::memcpy(user.data() + 0x43, &number, 8);
    std::copy(user.begin(), user.end(), body.begin() + 40);
    Bytes u = user, bd = body;
    CHECK(character_no::patch(u, bd));
    const auto patched = [](Bytes a, Bytes b) {
        const size_t na = a.size(), nb = b.size();
        character_no::describe(a, b);
        character_no::patch(a, b);
        CHECK(a.size() == na && b.size() == nb);
    };
    mangle(user, [&](const Bytes& m) { patched(m, body); });
    mangle(body, [&](const Bytes& m) { patched(user, m); });

    Bytes pet = make_load(LoadSpec{});
    mangle(pet, [](const Bytes& b) {
        Bytes m = b;
        const float to[3] = {1, 2, 3};
        net::load_records::make_pet_copy(m, 0x70100001, 0xA0100001, 0xC0100001, to);
        CHECK(m.size() == b.size());
        key_context::lines(key_context::find(b, 0xA0100001));
    });
}

void test_junk() {
    test_junk_protocol();
    test_junk_reliable();
    test_junk_relay();
    test_junk_payloads();
    test_junk_game_messages();
    test_junk_loads();
}
