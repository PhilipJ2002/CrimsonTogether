// "Share quests and boss fights" (share_gate.h). Included by tests.cpp.

// Connected, our answer sent and theirs (-1: none) in.
ShareGate linked_gate(bool mine, ShareGate::Backup backup, int theirs) {
    ShareGate g;
    g.mine = mine;
    g.backup = backup;
    g.on_link(0);
    g.on_sent(0);
    if (theirs >= 0) g.on_message({static_cast<uint8_t>(theirs)});
    return g;
}

// One player's game for the run below: a real session, and the gate driven as coop.cpp drives it.
struct SharePlayer {
    ShareGate gate;
    ShareGate::Backup result;  // how its backup ends...
    uint32_t backup_ms;        // ...and when
    std::unique_ptr<ClientSession> session;
    uint32_t epoch = 0;
    uint32_t steps_out = 0, steps_in = 0;  // quest steps since sharing went on, on this connection

    bool ready(uint32_t now) const {
        return gate.mine && result == ShareGate::Backup::Done && static_cast<int32_t>(now - backup_ms) >= 0;
    }
    bool on() const { return epoch && gate.state() == ShareGate::State::Sharing; }
    void sync(uint32_t now) {
        const uint32_t e = session->state() == ClientSession::State::Connected ? session->epoch() : 0;
        if (e == epoch) return;
        epoch = e;
        gate.on_link(now);
        steps_out = steps_in = 0;
    }
    void answer(uint32_t now) {
        gate.backup = static_cast<int32_t>(now - backup_ms) >= 0 ? result : ShareGate::Backup::Pending;
        if (epoch && gate.answer_due(now) && session->send_reliable(proto::RelKind::Share, gate.encode(), now)) {
            gate.on_sent(now);
        }
    }
};

// Two games over a bad link (lost, late, doubled and reordered datagrams, cuts), restarted and replaced
// at any moment, with backups that end late or fail. Shared never without both boxes and both backups;
// each quest step arrives once, in order, at a side that shares too; and once the link is good again
// both sides agree, and share if and only if both can.
void test_share_gate_bad_link() {
    size_t shared_runs = 0, steps = 0, restarts = 0;
    for (uint32_t run = 0; run < 150; ++run) {
        uint32_t seed = run * 7919 + 1;
        const auto roll = [&](uint32_t below) {  // xorshift
            seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
            return seed % below;
        };
        struct Datagram {
            uint32_t due;
            size_t to;
            std::vector<uint8_t> bytes;
        };
        std::vector<Datagram> wire;
        SharePlayer p[2];  // host, guest
        uint32_t now = 0u - roll(120000);  // some runs cross the clock's wrap-around
        uint32_t cut_until = now;
        bool calm = false;
        const auto send = [&](size_t to, const std::vector<uint8_t>& b) {
            if (!calm && (static_cast<int32_t>(cut_until - now) > 0 || roll(100) < 25)) return;
            for (uint32_t copies = !calm && roll(20) == 0 ? 2 : 1; copies; --copies) {
                wire.push_back({now + roll(calm ? 30 : 400), to, b});
            }
        };
        // Another process on side `i`, with a backup of its own: the same player again, or someone else.
        const auto start = [&](size_t i, bool someone_else) {
            const bool box = someone_else ? roll(4) != 0 : p[i].gate.mine;
            p[i] = {};
            p[i].gate.mine = box;
            p[i].result = roll(4) ? ShareGate::Backup::Done : ShareGate::Backup::Failed;
            p[i].backup_ms = now + roll(20000);
            p[i].session = std::make_unique<ClientSession>(
                "P", 1, [&send, i](const std::vector<uint8_t>& b) { send(1 - i, b); }, ClientSession::EventFn{},
                i ? ClientSession::Role::Initiator : ClientSession::Role::Responder);
            p[i].session->set_game_handlers({}, [&, i](const ReliableChannel::Message& m, uint32_t t) {
                p[i].sync(t);
                if (m.kind == proto::RelKind::Share) {
                    p[i].gate.on_message(m.bytes);
                    p[i].answer(t);
                } else if (m.kind == proto::RelKind::Story) {
                    CHECK(p[i].on());
                    CHECK(m.bytes == std::vector<uint8_t>{static_cast<uint8_t>(p[i].steps_in++)});
                    ++steps;
                }
            });
        };
        start(0, true);
        start(1, true);
        uint32_t last_start = now;
        for (uint32_t t = 0; t < 100000; t += 20) {
            now += 20;
            calm = t >= 60000;
            if (!calm && now - last_start > 6000 && roll(500) == 0) {
                const size_t who = roll(2);
                wire.clear();  // a game takes longer to start than a datagram to arrive
                start(who, roll(2) == 0);
                last_start = now;
                ++restarts;
            }
            if (!calm && roll(700) == 0) cut_until = now + roll(12000);
            for (size_t i = 0; i < 2; ++i) {
                std::vector<Datagram> due;
                for (size_t k = wire.size(); k-- > 0;) {  // the latest first: reordered
                    if (wire[k].to != i || static_cast<int32_t>(now - wire[k].due) < 0) continue;
                    due.push_back(std::move(wire[k]));
                    wire.erase(wire.begin() + static_cast<ptrdiff_t>(k));
                }
                for (const auto& d : due) p[i].session->on_datagram(d.bytes, now);
                p[i].session->tick(now);
                p[i].sync(now);
                p[i].answer(now);
                if (p[i].on() && t % 500 == 0 &&
                    p[i].session->send_reliable(proto::RelKind::Story, {static_cast<uint8_t>(p[i].steps_out)}, now)) {
                    ++p[i].steps_out;
                }
                CHECK(!p[i].on() || p[i].ready(now));
            }
        }
        CHECK(p[0].epoch && p[1].epoch);
        const bool both = p[0].ready(now) && p[1].ready(now);
        CHECK(p[0].on() == both && p[1].on() == both);
        shared_runs += both;
    }
    CHECK(shared_runs > 20 && shared_runs < 130 && steps > 1000 && restarts > 300);  // the run tried something
}

void test_share_gate() {
    using G = ShareGate;
    using B = G::Backup;
    using S = G::State;
    // On only with both boxes and both backups: every combination.
    for (bool mine : {false, true}) {
        for (B backup : {B::Pending, B::Done, B::Failed}) {
            for (int theirs = -1; theirs <= 9; ++theirs) {
                const G g = linked_gate(mine, backup, theirs);
                CHECK((g.state() == S::Sharing) == (mine && backup == B::Done && theirs == 3));
            }
        }
    }
    {   // wire: both sides agree, and anything malformed means no
        G host = linked_gate(true, B::Done, -1), guest = linked_gate(true, B::Done, -1);
        host.on_message(guest.encode());
        guest.on_message(host.encode());
        CHECK(host.state() == S::Sharing && guest.state() == S::Sharing);
        for (const std::vector<uint8_t>& bad : {std::vector<uint8_t>{}, std::vector<uint8_t>{3, 3},
                                                std::vector<uint8_t>{7}, std::vector<uint8_t>{0xFF}}) {
            host.on_message({3});
            CHECK(host.state() == S::Sharing);
            host.on_message(bad);
            CHECK(host.state() == S::OnlyMe);
        }
        guest.mine = false;  // came back with the box cleared
        host.on_message(guest.encode());
        CHECK(host.state() == S::OnlyMe);
        CHECK(guest.state() == S::OnlyThem);
    }
    {   // our yes goes out before anything is shared: a full channel (nothing sent yet) means not sharing
        G g = linked_gate(true, B::Pending, 3);
        g.backup = B::Done;
        CHECK(g.answer_due(1) && g.state() == S::BackingUp);
        g.on_sent(1);
        CHECK(!g.answer_due(2) && g.state() == S::Sharing);
    }
    {   // another connection: the yes of the one before is worth nothing, theirs or ours
        G g = linked_gate(true, B::Done, 3);
        g.on_link(60000);
        CHECK(g.state() == S::NoAnswer && g.answer_due(60000));
        g.on_message({3});
        CHECK(g.state() == S::BackingUp);
        g.on_sent(60000);
        CHECK(g.state() == S::Sharing);
    }
    {   // our answer again every 10 s, but only with the box ticked; also when the clock wraps around
        for (bool mine : {false, true}) {
            G g = linked_gate(mine, B::Pending, -1);
            const uint32_t t = 0xFFFFFF00u;
            g.on_sent(t);
            CHECK(!g.answer_due(t + G::kAgainMs - 1));
            CHECK(g.answer_due(t + G::kAgainMs) == mine);
            g.backup = B::Done;  // changed: at once
            CHECK(g.answer_due(t + 1));
        }
    }
    {   // what the player is told
        CHECK(linked_gate(false, B::Pending, -1).state() == S::Off);
        CHECK(linked_gate(false, B::Pending, 0).state() == S::Off);
        CHECK(linked_gate(true, B::Pending, 0).state() == S::OnlyMe);
        CHECK(linked_gate(true, B::Pending, 1).state() == S::BackingUp);  // their copy is still running
        CHECK(linked_gate(true, B::Done, 1).state() == S::BackingUp);
        CHECK(linked_gate(true, B::Pending, 3).state() == S::BackingUp);
        CHECK(linked_gate(true, B::Failed, 3).state() == S::BackupFailed);
        const G failed = linked_gate(true, B::Failed, -1);  // and they hear that it will not come
        CHECK(linked_gate(true, B::Done, failed.flags()).state() == S::TheirBackupFailed);
        CHECK(linked_gate(false, B::Done, failed.flags()).state() == S::OnlyThem);
    }
    {   // no answer (an older build) is told after 5 s, a plain no at once; also when the clock wraps around
        G g = linked_gate(true, B::Done, -1);
        const uint32_t t = 0xFFFFF000u;
        g.on_link(t);
        CHECK(g.shown(t) == S::Off && g.shown(t + G::kAnswerMs - 1) == S::Off);
        CHECK(g.shown(t + G::kAnswerMs) == S::NoAnswer);
        g.on_message({0});
        CHECK(g.shown(t) == S::OnlyMe);
    }
    test_share_gate_bad_link();
}
