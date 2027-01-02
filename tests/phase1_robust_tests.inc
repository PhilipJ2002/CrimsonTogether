// Phase 1 (robustness): playout delay, traffic stats, peer loading notice,
// save backup rotation, exit marker, session timeout setter. Included by tests.cpp.

void test_playout_delay() {
    {
        // Nothing measured: the cap. Then down towards (jitter - 60) x1.15 + 8, at most 10 % of the time.
        PlayoutDelay d(120, 300);
        CHECK(d.current() == 300 && d.target() == 300);
        uint32_t t = 0;
        for (; t <= 1000; t += 20) d.add_lateness(t % 100 == 0 ? 40 : 10, t);
        CHECK(d.worst() == 40);
        CHECK(d.target() == 120);  // the client covers 40 by itself: the floor
        d.update(1000);           // first update: only starts the clock
        CHECK(d.current() == 300);
        d.add_lateness(10, 1050);
        d.update(1100);  // 100 ms passed: 10 ms at most
        CHECK(d.current() == 290);
        for (t = 1100; t <= 5000; t += 20) {
            d.add_lateness(10, t);
            d.update(t);
        }
        CHECK(d.current() == 120);
        // A worse network: the target rises with it, and so does the delay (glides).
        for (; t <= 6000; t += 20) {
            d.add_lateness(t == 5500 ? 260 : 10, t);
            d.update(t);
        }
        CHECK(d.target() == 238);  // (260 - 60) x 1.15 + 8
        CHECK(d.current() > 120 && d.current() < 238);
        for (; t <= 9000; t += 20) {
            d.add_lateness(10, t);
            d.update(t);
        }
        CHECK(d.current() == 238);
    }
    {
        // Worst of the current or previous 10 s window, then forgotten.
        PlayoutDelay d(0, 300);
        d.add_lateness(100, 0);
        for (uint32_t t = 100; t < 19000; t += 100) d.add_lateness(5, t);
        CHECK(d.worst() == 100);  // previous window
        CHECK(d.target() == 54);  // (100 - 60) x 1.15 + 8
        for (uint32_t t = 19000; t < 21000; t += 100) d.add_lateness(5, t);
        CHECK(d.worst() == 5);
        CHECK(d.target() == 0);
    }
    // The copy never stops for a lateness like one just seen: after 100 ms of hold and 16 for the network thread
    // the step is in, 24 ms before the client (200 behind) draws it.
    for (int64_t late = 0; late <= 300; late += 10) {
        PlayoutDelay d(0, 300);
        d.add_lateness(late, 0);
        CHECK(d.target() + 200 >= late + 100 + 16 + 24);
    }
    {
        // floor == cap: the old fixed delay, whatever the network does.
        PlayoutDelay d(300, 300);
        for (uint32_t t = 0; t < 3000; t += 20) {
            d.add_lateness(5, t);
            CHECK(d.update(t) == 300);
        }
        PlayoutDelay high(500, 300);  // a floor above the cap is the cap
        CHECK(high.floor_ms() == 300 && high.update(0) == 300);
    }
    {
        // Snap: a teleport, or more than 300 ms off.
        PlayoutDelay d(100, 1000);
        d.update(0);
        for (uint32_t t = 0; t < 500; t += 20) d.add_lateness(10, t);
        CHECK(d.target() == 100);
        CHECK(d.update(500) == 100);  // 1000 -> 100: 900 off, snapped
        CHECK(d.snaps() == 1);
        PlayoutDelay e(100, 300);
        e.update(0);
        for (uint32_t t = 0; t < 500; t += 20) e.add_lateness(10, t);
        CHECK(!e.observe_position(0, 0, 0));
        CHECK(!e.observe_position(10, 0, 0));
        CHECK(e.update(520) == 248);  // glides: 300 - 10 % of 520
        CHECK(e.observe_position(10, 0, 20));  // 20 m: a teleport
        CHECK(e.teleports() == 1);
        CHECK(e.update(540) == 100);  // snapped
    }
    {
        // A gap > 250 ms holds the delay, and the first lateness after it is the stall, not jitter.
        PlayoutDelay d(50, 300);
        d.update(0);
        for (uint32_t t = 0; t <= 400; t += 20) {
            d.add_lateness(10, t);
            d.update(t);
        }
        const uint32_t before = d.current();
        CHECK(!d.holding(500));
        CHECK(d.holding(700));
        CHECK(d.update(700) == before);  // no events for 300 ms: held
        d.add_lateness(280, 700);         // the stalled packet
        CHECK(d.worst() == 10);
        CHECK(d.gaps() == 1);
        d.add_lateness(30, 720);  // after it: counted again
        CHECK(d.worst() == 30);
    }
    {
        // reset(): back to the cap; negative lateness counts as 0.
        PlayoutDelay d(20, 300);
        d.add_lateness(-50, 0);
        CHECK(d.worst() == 0 && d.target() == 20);
        d.reset();
        CHECK(d.current() == 300 && !d.worst());
    }
}

std::vector<uint8_t> datagram(proto::Body body, uint32_t seq) {
    proto::Packet p;
    p.seq = seq;
    p.body = std::move(body);
    return proto::encode(p);
}

void test_traffic_stats() {
    using T = TrafficStats;
    {
        const auto ev = datagram(proto::GameEvent{proto::EventKind::Move, std::vector<uint8_t>(100, 1)}, 1);
        auto c = T::classify(ev);
        CHECK(c && c->key == T::make_key(T::kEvent, 1) && c->payload == 100 && c->seq == 1);
        proto::RelData rd;
        rd.kind = proto::RelKind::Loading;
        rd.chunk = {1};
        c = T::classify(datagram(rd, 2));
        CHECK(c && c->key == T::make_key(T::kReliable, 9) && c->payload == 1);
        c = T::classify(datagram(proto::Pong{1234}, 3));
        CHECK(c && c->key == T::make_key(T::kControl) && c->pong_origin == 1234u);
        c = T::classify(datagram(proto::RelAck{5, 0}, 4));
        CHECK(c && c->key == T::make_key(T::kAck) && c->payload == 0);
        CHECK(!T::classify(std::vector<uint8_t>{1, 2, 3}));
        CHECK(T::key_name(T::make_key(T::kEvent, 1)) == "ev:Move");
        CHECK(T::key_name(T::make_key(T::kReliable, 9)) == "rel:Loading");
        CHECK(T::key_name(T::make_key(T::kEvent, proto::kMaxEventKind)) == "ev:Weather");
        CHECK(T::key_name(T::make_key(T::kReliable, proto::kMaxRelKind)) == "rel:LineVoice");
        CHECK(T::key_name(T::make_key(T::kEvent, 200)) == "ev:200");
    }
    {
        auto s = std::make_unique<T>();
        s->set_link_overhead(28, true);
        const auto move = datagram(proto::GameEvent{proto::EventKind::Move, std::vector<uint8_t>(500, 0)}, 0);
        const auto rot = datagram(proto::GameEvent{proto::EventKind::Rotate, std::vector<uint8_t>(100, 0)}, 0);
        s->tick(0);
        for (int i = 0; i < 40; ++i) s->add(true, move, 10 + i * 20);
        for (int i = 0; i < 5; ++i) s->add(true, rot, 10 + i * 20);
        // Received: seq 1..20 with 5, 6, 7 missing (a streak of 3), 12 late.
        uint32_t t = 100;
        for (uint32_t seq : {1u, 2u, 3u, 4u, 8u, 9u, 10u, 11u, 13u, 12u, 14u}) {
            s->add(false, datagram(proto::PlayerState{}, seq), t += 10);
        }
        s->add(false, datagram(proto::Pong{900}, 15), 940);  // 40 ms
        s->tick(1000);
        const auto& w = s->last_second();
        CHECK(w.rows.size() == 4);  // Move, Rotate sent; State, Control (pong) received
        CHECK(w.rows[0].key == T::make_key(T::kEvent, 1));  // most bytes first
        CHECK(w.rows[0].sent.packets == 40 && w.rows[0].sent.payload == 40 * 500);
        CHECK(w.rows[0].sent.wire == 40 * (move.size() + 28));
        CHECK(w.sent.packets == 45);
        CHECK(w.received.packets == 12);
        CHECK(w.lost == 3);  // 5, 6, 7 (12 was late, given back)
        CHECK(w.max_loss_streak == 3);
        CHECK(s->ping_percentile(50, 1000) == 40u);
        const auto top = T::describe_top(w, 5);
        CHECK(top.find("ev:Move") == 0);
        // A restarted peer (seq far away) is not a loss.
        s->add(false, datagram(proto::PlayerState{}, 900000), 1100);
        s->add(false, datagram(proto::PlayerState{}, 900001), 1120);
        s->tick(2000);
        CHECK(s->last_second().lost == 0);
        // The 30 s window and its log line.
        CHECK(!s->take_long_ready());
        s->tick(30000);
        CHECK(s->take_long_ready() && !s->take_long_ready());
        CHECK(s->last_long().lost == 3 && s->last_long().sent.packets == 45);
        const auto line = s->log_line(30000);
        CHECK(line.find("Traffic 30 s") == 0 && line.find("top: ev:Move") != std::string::npos);
        CHECK(line.find("lost 3") != std::string::npos);
    }
    {
        // Percentiles: nearest rank over the last 30 s.
        auto s = std::make_unique<T>();
        for (uint32_t i = 1; i <= 20; ++i) s->add(false, datagram(proto::Pong{i * 1000 - i}, i), i * 1000);
        CHECK(s->ping_percentile(50, 20000) == 10u);
        CHECK(s->ping_percentile(95, 20000) == 19u);
        CHECK(s->ping_percentile(100, 20000) == 20u);
        CHECK(!s->ping_percentile(50, 100000));  // all older than 30 s
    }
}

void test_peer_loading() {
    PeerLoadWatch w(5000);
    CHECK(w.timeout_ms(0) == 5000);
    CHECK(!w.on_notice(false, 10));  // an end without a start: nothing
    CHECK(w.on_notice(true, 100));
    CHECK(w.peer_loading() && w.timeout_ms(200) == 60000);
    CHECK(!w.on_notice(true, 150));  // repeated
    CHECK(w.timeout_ms(30000) == 60000);
    CHECK(w.on_notice(false, 40000));
    w.on_traffic(40000);  // the notice's own datagram is not "traffic again"
    CHECK(!w.peer_loading() && w.timeout_ms(40500) == 60000);
    CHECK(w.timeout_ms(41000) == 60000);  // nothing after the end yet
    w.on_traffic(41200);
    CHECK(w.timeout_ms(41300) == 5000);  // flowing again for 1 s: restored
    CHECK(w.state() == PeerLoadWatch::State::Idle);
    // No traffic after the end: 10 s grace at most.
    w.on_notice(true, 50000);
    w.on_notice(false, 60000);
    CHECK(w.timeout_ms(69000) == 60000);
    CHECK(w.timeout_ms(70000) == 5000);
    // Traffic, but stale (silence > 1 s): still raised.
    w.on_notice(true, 80000);
    w.on_notice(false, 81000);
    w.on_traffic(81100);
    CHECK(w.timeout_ms(83000) == 60000);
    // Traffic right after the end, but not yet a second since: still raised.
    w.on_notice(true, 90000);
    w.on_notice(false, 91000);
    w.on_traffic(91100);
    CHECK(w.timeout_ms(91200) == 60000);
    w.on_traffic(92000);
    CHECK(w.timeout_ms(92050) == 5000);
    // A start that never ends: raised for 5 min at most.
    PeerLoadWatch x(5000);
    x.on_notice(true, 0);
    CHECK(x.timeout_ms(PeerLoadWatch::kMaxLoadingMs - 1) == 60000);
    CHECK(x.timeout_ms(PeerLoadWatch::kMaxLoadingMs) == 5000 && x.expired() == 1);
    // A debugger session's base above 60 s stays.
    PeerLoadWatch dbg(3600000);
    dbg.on_notice(true, 0);
    CHECK(dbg.timeout_ms(10) == 3600000);
    // reset(); wire format.
    x.on_notice(true, 10);
    x.reset();
    CHECK(!x.peer_loading() && x.timeout_ms(20) == 5000);
    CHECK(PeerLoadWatch::decode(PeerLoadWatch::encode(true)) == true);
    CHECK(PeerLoadWatch::decode(PeerLoadWatch::encode(false)) == false);
    CHECK(!PeerLoadWatch::decode(std::vector<uint8_t>{2}));
    CHECK(!PeerLoadWatch::decode(std::vector<uint8_t>{1, 0}));
    CHECK(!PeerLoadWatch::decode(std::vector<uint8_t>{}));
}

void test_player_place() {
    using P = PlayerPlace;
    // Wire: there and back, and neither notice reads as the other (an older build knows only the first).
    for (const P& p : {P{}, P{100, false}, P{4711, true}, P{P::kOnTheWay, false}}) {
        CHECK(P::decode(P::encode(p)) == p);
        CHECK(!PeerLoadWatch::decode(P::encode(p)));
    }
    CHECK(!P::decode(PeerLoadWatch::encode(true)) && !P::decode(PeerLoadWatch::encode(false)));
    const auto bytes = [](uint8_t kind, uint8_t scene, uint32_t area) {
        std::vector<uint8_t> b{kind, scene, 0, 0, 0, 0};
        std::memcpy(b.data() + 2, &area, 4);
        return b;
    };
    CHECK(!P::decode(bytes(2, 2, 100)) && !P::decode(bytes(3, 0, 100)));
    CHECK(!P::decode(std::vector<uint8_t>{2, 0, 100, 0, 0}) && !P::decode(std::vector<uint8_t>{2, 0, 100, 0, 0, 0, 0}));
    // Not an area of the game's (100.0f): not known, so nothing is switched off.
    CHECK(P::decode(bytes(2, 1, 0x42C80000)) == (P{0, true}));
    CHECK(P::known(100) == 100 && P::known(0x1000000) == 0 && P::known(P::kOnTheWay) == 0);

    CHECK(!P::apart(100, 100) && P::apart(100, 7) && P::apart(7, 100));
    CHECK(!P::apart(0, 7) && !P::apart(7, 0) && !P::apart(0, P::kOnTheWay) && !P::apart(P::kOnTheWay, 0));
    CHECK(P::apart(100, P::kOnTheWay) && P::apart(P::kOnTheWay, 100) && P::apart(P::kOnTheWay, P::kOnTheWay));

    // A whole trip: named at once, there only after the loading screen.
    CHECK(P::next(0, 0, true) == 0);
    CHECK(P::next(0, 100, false) == 100);    // the first load of a save: nothing was left behind
    CHECK(P::next(100, 100, false) == 100);  // a fast travel or a respawn in the same area
    CHECK(P::next(100, 7, false) == P::kOnTheWay && P::next(P::kOnTheWay, 7, false) == P::kOnTheWay);
    CHECK(P::next(P::kOnTheWay, 7, true) == 7);
    CHECK(P::next(7, 100, false) == P::kOnTheWay && P::next(P::kOnTheWay, 100, true) == 100);
    CHECK(P::next(100, 0, false) == 0 && P::next(P::kOnTheWay, 0, false) == 0);  // no longer readable: as if never told
}

void test_session_timeout_setter() {
    Harness h;
    h.session.tick(0);
    h.deliver(proto::Welcome{"peer"}, 10);
    CHECK(h.session.timeout_ms() == ClientSession::kTimeoutMs);
    h.session.set_timeout_ms(60000);
    h.session.tick(10 + ClientSession::kTimeoutMs + 100);
    CHECK(h.session.state() == ClientSession::State::Connected);  // raised: still there
    h.session.tick(10 + 59000);
    CHECK(h.session.state() == ClientSession::State::Connected);
    h.session.set_timeout_ms(ClientSession::kTimeoutMs);
    h.session.tick(10 + 59001);
    CHECK(h.session.state() == ClientSession::State::Connecting);  // back to 5 s: long silent
    h.session.set_timeout_ms(0);  // nonsense: clamped
    CHECK(h.session.timeout_ms() >= 1000);
}

void test_session_loading_kind_is_new() {
    // Loading is a known kind now; an older build (kMaxRelKind 8) acknowledges
    // and drops it, which is what made a protocol bump unnecessary.
    // 0.5.69: Chat (10) came after it the same way.
    static_assert(static_cast<uint8_t>(proto::RelKind::LineVoice) == proto::kMaxRelKind);
    static_assert(static_cast<uint8_t>(proto::RelKind::Loading) < proto::kMaxRelKind);
    static_assert(static_cast<uint8_t>(proto::RelKind::Loading) > 8);
    Harness h;
    h.session.tick(0);
    h.deliver(proto::Welcome{"peer"}, 10);
    int got = 0;
    h.session.set_game_handlers({}, [&](const ReliableChannel::Message& m, uint32_t) {
        got += m.kind == proto::RelKind::Loading;
    });
    proto::RelData rd;
    rd.stream = 1;
    rd.msg_id = 1;
    rd.kind = proto::RelKind::Loading;
    rd.chunk = PeerLoadWatch::encode(true);
    h.deliver(rd, 20);
    CHECK(got == 1 && h.session.stats().unknown_kinds == 0);
    rd.msg_id = 2;
    rd.kind = static_cast<proto::RelKind>(proto::kMaxRelKind + 1);  // a newer one still drops
    h.deliver(rd, 30);
    CHECK(got == 1 && h.session.stats().unknown_kinds == 1);
}

// A save folder and its backups, in a temporary folder of their own.
struct SaveRoom {
    std::filesystem::path base, save, root;
    SaveRoom() {
        static int rooms = 0;
        base = std::filesystem::temp_directory_path() /
               ("CrimsonTogether_save_backup_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                "_" + std::to_string(++rooms));
        save = base / "save";
        root = base / "save_crimson_together_backups";
        std::filesystem::create_directories(save);
    }
    ~SaveRoom() {
        std::error_code ec;
        std::filesystem::remove_all(base, ec);
    }
    static void put(const std::filesystem::path& p, char c, size_t size = 2000) {
        std::filesystem::create_directories(p.parent_path());
        std::ofstream f(p, std::ios::binary);
        f << std::string(size, c);
        CHECK(f.good());
    }
    static std::string get(const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        return {std::istreambuf_iterator<char>(f), {}};
    }
    std::vector<std::string> backups() const {
        std::vector<std::string> names;
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(root, ec)) {
            if (e.path().filename() != save_backup::kNotShared) names.push_back(e.path().filename().string());
        }
        std::sort(names.begin(), names.end());
        return names;
    }
    static void junction(const std::filesystem::path& link, const std::filesystem::path& target) {
        CHECK(std::system(("mklink /J \"" + link.string() + "\" \"" + target.string() + "\" >nul").c_str()) == 0);
    }
};

const auto no_wait = [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); };  // a virus scanner's look

// However many sessions later: the save from before sharing is still there, next to the newest ones.
void test_save_backup_before_sharing() {
    namespace fs = std::filesystem;
    namespace sb = save_backup;
    SaveRoom t;
    const fs::path file = t.save / "slot1" / "save.save";
    const auto session = [&](int day, bool sharing) {
        const auto r = sb::run(t.save, t.root, sb::stamp(2026, 12, day, 20, 0, 0), sharing, no_wait);
        CHECK(r.status == sb::Result::Status::Done);
        return r.name;
    };
    t.put(file, 'a');
    for (int day = 1; day <= 7; ++day) CHECK(session(day, false) == sb::stamp(2026, 12, day, 20, 0, 0));
    t.put(file, 'b');  // the last of their own progress
    CHECK(session(8, true) == "before-sharing-20261208-200000");
    CHECK(t.backups().size() == 6);  // it takes no place of the newest 5
    t.put(file, 'c');  // and what sharing made of it
    for (int day = 9; day <= 20; ++day) CHECK(session(day, true) == sb::stamp(2026, 12, day, 20, 0, 0));
    const std::vector<std::string> kept = {"20261216-200000", "20261217-200000", "20261218-200000",
                                           "20261219-200000", "20261220-200000", "before-sharing-20261208-200000"};
    CHECK(t.backups() == kept);
    CHECK(t.get(t.root / "before-sharing-20261208-200000" / "slot1" / "save.save") == std::string(2000, 'b'));
    CHECK(session(21, false) == "20261221-200000");  // sharing off again
    // Its contents moved out by hand (to go back to them): there is none, so the next one is it.
    fs::remove_all(t.root / "before-sharing-20261208-200000" / "slot1");
    CHECK(session(22, true) == "before-sharing-20261222-200000");
    // One cut short does not count, and does not stay.
    fs::remove_all(t.root / "before-sharing-20261222-200000");
    t.put(t.root / "before-sharing-20261222-200000.partial" / "slot1" / "save.save", 'x');
    CHECK(session(23, true) == "before-sharing-20261223-200000");
    CHECK(!fs::exists(t.root / "before-sharing-20261222-200000.partial"));
    // Some sessions without sharing, and it begins again: what was played in between is kept as well. The player sees
    // nothing but copies in that folder.
    CHECK(session(24, true) == "20261224-200000");
    CHECK(session(25, false) == "20261225-200000");
    const DWORD look = GetFileAttributesW((t.root / sb::kNotShared).c_str());
    CHECK(look != INVALID_FILE_ATTRIBUTES && (look & FILE_ATTRIBUTE_HIDDEN) != 0);
    CHECK(session(26, false) == "20261226-200000");
    t.put(file, 'd');
    CHECK(session(27, true) == "before-sharing-20261227-200000" && !fs::exists(t.root / sb::kNotShared));
    CHECK(session(28, true) == "20261228-200000");
    // Another slot, played alone and never with the mod until now. Files that are no saves are not worth a copy.
    t.put(t.save / "slot2" / "save.save", 'e');
    CHECK(session(29, true) == "before-sharing-20261229-200000");
    t.put(t.save / "slot2" / "save.save", 'f');
    t.put(t.save / "slot3" / "save.save", 'g', 0);
    t.put(t.save / "options.xml", 'o');
    for (int day = 1; day <= 6; ++day) {
        const auto r = sb::run(t.save, t.root, sb::stamp(2027, 1, day, 20, 0, 0), true, no_wait);
        CHECK(r.name == sb::stamp(2027, 1, day, 20, 0, 0));
    }
    CHECK(t.get(t.root / "before-sharing-20261227-200000" / "slot1" / "save.save") == std::string(2000, 'd'));
    CHECK(t.get(t.root / "before-sharing-20261229-200000" / "slot2" / "save.save") == std::string(2000, 'e'));
    CHECK(t.backups().size() == 5 + 4);  // the newest five, those three, and the folder emptied by hand
}

// Done means whole: everything is in the copy, and it is one moment of the save.
void test_save_backup_whole() {
    namespace fs = std::filesystem;
    namespace sb = save_backup;
    using S = sb::Result::Status;
    const std::string stamp = "20261201-200000";
    {   // nothing worth the name of a save: never "backed up"
        SaveRoom t;
        CHECK(sb::run(t.save, t.root, stamp, true, no_wait).status == S::NoSave);  // empty
        fs::create_directories(t.save / "76561190000000000" / "slot1");
        CHECK(sb::run(t.save, t.root, stamp, true, no_wait).status == S::NoSave);  // only folders
        t.put(t.save / "steam_autocloud.vdf", 'v', 60);
        CHECK(sb::run(t.save, t.root, stamp, true, no_wait).status == S::NoSave);
        t.put(t.save / "76561190000000000" / "options.xml", 'o', 5000);  // settings are no save
        t.put(t.save / "76561190000000000" / "slot1" / "save.save", 's', 0);  // nor is one never written
        CHECK(sb::run(t.save, t.root, stamp, true, no_wait).status == S::NoSave);
        CHECK(!fs::exists(t.root));
        const auto later = [&] { t.put(t.save / "76561190000000000" / "slot1" / "save.save", 'a'); };
        CHECK(sb::run(t.save, t.root, stamp, true, later).status == S::Done);  // the game was just writing it
    }
    {   // hidden, read-only, empty, old, or on another disk through a link: all of it
        SaveRoom t;
        t.put(t.save / "slot1" / "save.save", 'a');
        t.put(t.save / "slot2" / "locked.save", 'b');
        SetFileAttributesW((t.save / "slot2" / "locked.save").c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_READONLY);
        t.put(t.save / "slot2" / "nothing.save", 'n', 0);
        fs::create_directories(t.save / "slot3" / "empty");
        const auto long_ago = fs::file_time_type::clock::now() - std::chrono::hours(1000);
        fs::last_write_time(t.save / "slot1" / "save.save", long_ago);
        t.put(t.base / "other disk" / "save.save", 'c', 3000000);  // more than one read
        t.junction(t.save / "slot4", t.base / "other disk");
        const auto r = sb::run(t.save, t.root, stamp, false, no_wait);
        const fs::path copy = t.root / stamp;
        CHECK(r.status == S::Done && r.files == 4 && r.bytes == 3004000);
        CHECK(t.get(copy / "slot1" / "save.save") == std::string(2000, 'a'));
        CHECK(fs::last_write_time(copy / "slot1" / "save.save") == long_ago);
        CHECK(t.get(copy / "slot2" / "locked.save") == std::string(2000, 'b'));
        CHECK((GetFileAttributesW((copy / "slot2" / "locked.save").c_str()) & 3) == 3);
        CHECK(fs::exists(copy / "slot2" / "nothing.save") && fs::is_directory(copy / "slot3" / "empty"));
        CHECK(t.get(copy / "slot4" / "save.save") == std::string(3000000, 'c'));
        CHECK(fs::symlink_status(copy / "slot4").type() == fs::file_type::directory);
        // Such a copy can also be removed again, and the other disk's folder is not touched by that.
        CHECK(sb::run(t.save, t.root, "20261202-200000", false, no_wait, 1).removed.size() == 1);
        CHECK(!fs::exists(copy) && fs::exists(t.base / "other disk" / "save.save"));
        // A link in circles, or one that leads nowhere: no backup, rather than one with a hole in it.
        t.junction(t.save / "slot1" / "again", t.save);
        CHECK(sb::run(t.save, t.root, stamp, false, no_wait).status == S::Failed);
        fs::remove(t.save / "slot1" / "again");
        fs::remove_all(t.base / "other disk");
        const auto hole = sb::run(t.save, t.root, stamp, false, no_wait);
        CHECK(hole.status == S::Failed && hole.error.find("slot4: ") == 0);
        CHECK(t.backups() == std::vector<std::string>{"20261202-200000"});
    }
    {   // the game saves while we copy: only the contents tell; then a slot more, then one less
        SaveRoom t;
        const fs::path one = t.save / "slot1" / "save.save", two = t.save / "slot2" / "save.save";
        t.put(one, 'a');
        int waits = 0;
        const auto r = sb::run(t.save, t.root, stamp, false, [&] {
            ++waits;  // between copy and check, or between two tries
            if (waits == 1) t.put(one, 'b');
            if (waits == 3) t.put(two, 'c');
            if (waits == 5) fs::remove(one);
        });
        CHECK(r.status == S::Done && waits == 7 && t.backups() == std::vector<std::string>{stamp});
        CHECK(!fs::exists(t.root / stamp / "slot1" / "save.save"));
        CHECK(t.get(t.root / stamp / "slot2" / "save.save") == std::string(2000, 'c'));
    }
    {   // the game keeps its save open: a listing of the folder still says 0 bytes then
        SaveRoom t;
        const HANDLE h = CreateFileW((t.save / "save.save").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                                     0, nullptr);
        const std::string bytes(5000, 'a');
        DWORD n = 0;
        CHECK(WriteFile(h, bytes.data(), 5000, &n, nullptr));
        const auto r = sb::run(t.save, t.root, stamp, false, no_wait);
        CHECK(r.status == S::Done && r.bytes == 5000 && t.get(t.root / stamp / "save.save") == bytes);
        CloseHandle(h);
    }
    {   // a copy that is not what was written: not a backup either
        SaveRoom t;
        t.put(t.save / "save.save", 'a');
        int waits = 0;
        const auto r = sb::run(t.save, t.root, stamp, false, [&] {
            ++waits;
            if (waits == 1) t.put(t.root / (stamp + ".partial") / "save.save", 'x');
            if (waits == 3) t.put(t.root / (stamp + ".partial") / "save.save", 'a', 3000);
        });
        CHECK(r.status == S::Done && waits == 5);
        CHECK(t.get(t.root / stamp / "save.save") == std::string(2000, 'a'));
    }
    {   // it never works out: the older ones stay, and nothing that looks like a new one
        SaveRoom t;
        const fs::path file = t.save / "slot1" / "save.save";
        t.put(file, 'a');
        std::vector<std::string> older;
        for (int day = 1; day <= 5; ++day) {
            older.push_back(sb::stamp(2026, 11, day, 20, 0, 0));
            CHECK(sb::run(t.save, t.root, older.back(), false, no_wait).status == S::Done);
        }
        int waits = 0;
        auto r = sb::run(t.save, t.root, stamp, true, [&] { t.put(file, static_cast<char>('b' + ++waits % 20)); });
        CHECK(r.status == S::Failed && r.error.find("slot1\\save.save: ") == 0 && r.removed.empty());
        CHECK(t.backups() == older);
        // Another program has the save for itself, for good or for a moment.
        const HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        r = sb::run(t.save, t.root, stamp, true, no_wait);
        CHECK(r.status == S::Failed && r.error.find("slot1\\save.save: ") == 0 && t.backups() == older);
        bool closed = false;
        r = sb::run(t.save, t.root, stamp, true, [&] {
            if (!closed) closed = CloseHandle(h) != 0;
        });
        CHECK(r.status == S::Done && t.get(t.root / r.name / "slot1" / "save.save") == t.get(file));
    }
    {   // another program keeps a file of a failed try's copy open: the next try does without that name
        SaveRoom t;
        t.put(t.save / "save.save", 'a');
        HANDLE h = INVALID_HANDLE_VALUE;
        int waits = 0;
        const auto r = sb::run(t.save, t.root, stamp, false, [&] {
            if (++waits != 1) return;
            h = CreateFileW((t.root / (stamp + ".partial") / "save.save").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, 0, nullptr);
            t.put(t.save / "save.save", 'b');
        });
        CHECK(h != INVALID_HANDLE_VALUE);
        CHECK(r.status == S::Done && r.name == stamp + "-2" && waits == 3);
        CHECK(t.get(t.root / r.name / "save.save") == std::string(2000, 'b'));
        CloseHandle(h);
        CHECK(sb::run(t.save, t.root, stamp, false, no_wait).status == S::Done);
        CHECK(!fs::exists(t.root / (stamp + ".partial")));
    }
    {   // a path that gets too long in the copy, even if nothing is in it
        SaveRoom t;
        fs::path deep = t.save;
        while (deep.native().size() < 220) deep /= "0123456789";
        fs::create_directories(deep);
        t.put(t.save / "save.save", 'a');
        CHECK(sb::run(t.save, t.root, stamp, true, no_wait).status == S::Failed && t.backups().empty());
    }
    {   // the disk almost full: not even tried (the size is only said, a sparse file takes no room)
        SaveRoom t;
        const fs::path file = t.save / "save.save";
        t.put(file, 'a');
        const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        DWORD n = 0;
        const bool sparse = DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &n, nullptr) != 0;
        CloseHandle(h);
        if (sparse) {
            fs::resize_file(file, fs::space(t.base).available + sb::kMaxBytes);  // so big it is never copied
            const auto r = sb::run(t.save, t.root, stamp, true, no_wait);
            CHECK(r.status == S::Failed && r.error == "the disk is almost full" && !fs::exists(t.root));
        }
    }
}

// The game saves in the middle of our copy, in the two ways that an open file normally refuses: with
// the file for itself alone, and by renaming a new one over it. It must never notice us.
void test_save_backup_beside_the_game() {
    namespace fs = std::filesystem;
    namespace sb = save_backup;
    for (const bool rename_over : {false, true}) {
        SaveRoom t;
        const fs::path file = t.save / "save.save", fresh = t.base / "fresh";
        const fs::path copy = t.root / "20261201-200000.partial" / "save.save";
        t.put(file, 'a', 16 << 20);
        t.put(fresh, 'b', 3000);
        std::atomic<bool> now{false};
        DWORD error = 0;
        std::thread game([&] {
            std::error_code ec;
            while (!now && (fs::file_size(copy, ec) == 0 || ec)) {
            }
            if (rename_over) {
                if (!MoveFileExW(fresh.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) error = GetLastError();
                return;
            }
            const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                error = GetLastError();
                return;
            }
            const std::string bytes(3000, 'b');
            DWORD n = 0;
            if (!WriteFile(h, bytes.data(), 3000, &n, nullptr)) error = GetLastError();
            CloseHandle(h);
        });
        const auto saved = [&] {
            now = true;
            if (game.joinable()) game.join();
        };
        const auto r = sb::run(t.save, t.root, "20261201-200000", false, saved);
        saved();
        CHECK(error == 0);
        CHECK(r.status == sb::Result::Status::Done);
        CHECK(t.get(t.root / "20261201-200000" / "save.save") == std::string(3000, 'b'));
    }
}

// Only what we made is ever removed, and never by halves.
void test_save_backup_rotation() {
    namespace fs = std::filesystem;
    namespace sb = save_backup;
    SaveRoom t;
    t.put(t.save / "a.save", 'a');
    t.put(t.save / "b.save", 'b');
    for (int day = 1; day <= 5; ++day) sb::run(t.save, t.root, sb::stamp(2026, 12, day, 20, 0, 0), false, no_wait);
    // The player's own folder behind a link with a name like ours.
    t.put(t.base / "mine" / "precious.txt", 'p');
    t.junction(t.root / "20200101-000000", t.base / "mine");
    t.junction(t.root / "20200102-000000.partial", t.base / "mine");
    // Another program is looking into the oldest one: it stays, whole.
    const HANDLE h = CreateFileW((t.root / "20261201-200000" / "b.save").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                 OPEN_EXISTING, 0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    auto r = sb::run(t.save, t.root, "20261206-200000", false, no_wait);
    CHECK(r.status == sb::Result::Status::Done && r.removed.empty());
    CHECK(fs::exists(t.root / "20261201-200000" / "a.save") && fs::exists(t.root / "20261201-200000" / "b.save"));
    CloseHandle(h);
    r = sb::run(t.save, t.root, "20261207-200000", false, no_wait);
    CHECK(r.status == sb::Result::Status::Done && r.removed.size() == 2);
    const std::vector<std::string> left = {"20200101-000000", "20200102-000000.partial", "20261203-200000",
                                           "20261204-200000", "20261205-200000",         "20261206-200000",
                                           "20261207-200000"};
    CHECK(t.backups() == left);
    CHECK(fs::exists(t.base / "mine" / "precious.txt"));
    // Nor a file of the player's, even under the name the copy would get, or a link in one of our copies.
    t.put(t.root / "20261208-200000.partial", 'p', 10);
    t.junction(t.root / "20261207-200000" / "link", t.base / "mine");
    r = sb::run(t.save, t.root, "20261208-200000", false, no_wait, 1);
    CHECK(r.status == sb::Result::Status::Done && r.name == "20261208-200000-2" && r.removed.size() == 5);
    CHECK(t.get(t.root / "20261208-200000.partial") == std::string(10, 'p'));
    CHECK(fs::exists(t.base / "mine" / "precious.txt"));
}

// The clock was a year ahead for some sessions: those copies go first, not each new one from then on.
void test_save_backup_wrong_clock() {
    namespace sb = save_backup;
    SaveRoom t;
    t.put(t.save / "save.save", 'a');
    for (int day = 1; day <= 5; ++day) sb::run(t.save, t.root, sb::stamp(2027, 12, day, 20, 0, 0), false, no_wait);
    for (int day = 1; day <= 4; ++day) sb::run(t.save, t.root, sb::stamp(2026, 12, day, 20, 0, 0), false, no_wait);
    const std::vector<std::string> left = {"20261201-200000", "20261202-200000", "20261203-200000", "20261204-200000",
                                           "20271205-200000"};
    CHECK(t.backups() == left);
}

void test_save_backup() {
    namespace fs = std::filesystem;
    namespace sb = save_backup;
    CHECK(sb::stamp(2026, 11, 30, 9, 5, 7) == "20261130-090507");
    CHECK(sb::is_backup_name("20261130-090507"));
    CHECK(sb::is_backup_name("20261130-090507-2"));
    CHECK(!sb::is_backup_name("20261130-090507.partial"));
    CHECK(!sb::is_backup_name("20261130_090507"));
    CHECK(!sb::is_backup_name("my saves"));
    CHECK(!sb::is_backup_name("20261130-090507-"));
    CHECK(!sb::is_backup_name("20261130-090507-2x"));
    CHECK(!sb::is_backup_name("before-sharing-20261130-090507"));  // so it is never rotated out
    CHECK(sb::is_before_sharing_name("before-sharing-20261130-090507-2"));
    CHECK(!sb::is_before_sharing_name("before-sharing-mine") && !sb::is_before_sharing_name("20261130-090507"));
    {
        const auto r = sb::to_remove({"20261101-000000", "20261103-000000", "notes", "20261102-000000",
                                      "20261103-000000-2", "20261104-000000", "20261105-000000"},
                                     5, "20261105-000000");
        CHECK(r.size() == 1 && r[0] == "20261101-000000");
        const auto r2 = sb::to_remove({"20261103-000000", "20261103-000000-2", "20261103-000000-10"}, 1, "20261103-000000");
        CHECK(r2.size() == 2 && r2[0] == "20261103-000000-2" && r2[1] == "20261103-000000");
        CHECK(sb::to_remove({"a", "b"}, 0, "").empty());
    }
    // On a real temporary folder.
    std::error_code ec;
    const fs::path base = fs::temp_directory_path() / ("CrimsonTogether_save_backup_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::remove_all(base, ec);
    const fs::path save = base / "save", root = base / "save_crimson_together_backups";
    CHECK(sb::run(save, root, "20261130-100000", false, no_wait).status == sb::Result::Status::NoSave);
    CHECK(!fs::exists(root));
    fs::create_directories(save / "slot1");
    {
        std::ofstream f(save / "slot1" / "save.save", std::ios::binary);
        f << std::string(2000, 's');
        CHECK(f.good());
    }
    fs::create_directories(root / "keep me");               // not ours: never touched
    fs::create_directories(root / "20261101-000000.partial");  // a copy cut short: removed
    for (int i = 1; i <= 5; ++i) fs::create_directories(root / sb::stamp(2026, 11, i + 10, 0, 0, 0));
    auto r = sb::run(save, root, "20261130-100000", false, no_wait);
    CHECK(r.status == sb::Result::Status::Done && r.name == "20261130-100000");
    CHECK(r.files == 1 && r.bytes == 2000);
    CHECK(fs::exists(root / "20261130-100000" / "slot1" / "save.save"));
    CHECK(fs::exists(root / "keep me"));
    CHECK(!fs::exists(root / "20261101-000000.partial"));
    CHECK(r.removed.size() == 1 && r.removed[0] == "20261111-000000");
    CHECK(!fs::exists(root / "20261111-000000") && fs::exists(root / "20261112-000000"));
    // Same second again: "-2", and the oldest goes.
    r = sb::run(save, root, "20261130-100000", false, no_wait);
    CHECK(r.status == sb::Result::Status::Done && r.name == "20261130-100000-2");
    CHECK(fs::exists(root / "20261130-100000") && fs::exists(root / "20261130-100000-2"));
    CHECK(r.removed.size() == 1 && r.removed[0] == "20261112-000000");
    // An older stamp than all the rest (clock went back): it still stays.
    r = sb::run(save, root, "20200101-000000", false, no_wait);
    CHECK(r.status == sb::Result::Status::Done && fs::exists(root / "20200101-000000"));
    size_t ours = 0;
    for (const auto& e : fs::directory_iterator(root)) ours += sb::is_backup_name(e.path().filename().string());
    CHECK(ours == 5);
    // Too big: nothing copied.
    CHECK(sb::run(save, root, "20261130-110000", false, no_wait, 5, 1999).status == sb::Result::Status::TooBig);
    CHECK(!fs::exists(root / "20261130-110000"));
    fs::remove_all(base, ec);
    test_save_backup_before_sharing();
    test_save_backup_whole();
    test_save_backup_beside_the_game();
    test_save_backup_rotation();
    test_save_backup_wrong_clock();
}

void test_exit_marker() {
    namespace em = exit_marker;
    em::Marker m;
    m.clean = false;
    m.uptime_s = 3725;
    m.state = "connected to 'Bob'\nas guest";  // a line break never splits the file
    m.version = "0.4.7 (build 1234ABCD)";
    m.started = "2026-11-30 15:00:00";
    m.faults = 2;
    const auto text = em::format(m);
    const auto back = em::parse(text);
    CHECK(back && !back->clean && back->uptime_s == 3725 && back->faults == 2);
    CHECK(back && back->state == "connected to 'Bob' as guest" && back->version == m.version);
    CHECK(em::unclean_note(back) ==
          "previous run did not exit cleanly (ran at least 1 h 02 m, last state connected to 'Bob' as guest, 2 fault "
          "line(s) logged, started 2026-11-30 15:00:00, 0.4.7 (build 1234ABCD))");
    m.clean = true;
    CHECK(em::unclean_note(em::parse(em::format(m))).empty());
    CHECK(em::unclean_note(std::nullopt).empty());
    CHECK(!em::parse("garbage"));
    CHECK(!em::parse("crimson-together-exit 1\nuptime_s=5\n"));  // no clean line: not trusted
    const auto crlf = em::parse("crimson-together-exit 1\r\nclean=0\r\nuptime_s=42\r\nstate=\r\nfuture=x\r\n");
    CHECK(crlf && !crlf->clean && crlf->uptime_s == 42);
    CHECK(em::unclean_note(crlf) == "previous run did not exit cleanly (ran at least 42 s, last state unknown)");
    CHECK(em::duration(125) == "2 m 05 s");
    // 0.5.99: where the last fault was.
    em::Marker f;
    f.faults = 1;
    f.last_fault = "CharacterCreator.asi+0x604F0 (another mod)";
    const auto fb = em::parse(em::format(f));
    CHECK(fb && fb->last_fault == f.last_fault);
    CHECK(em::unclean_note(fb).find("1 fault line(s) logged, the last in CharacterCreator.asi+0x604F0 (another mod)") !=
          std::string::npos);
    CHECK(em::parse(em::format(m)) && em::parse(em::format(m))->last_fault.empty());
}
