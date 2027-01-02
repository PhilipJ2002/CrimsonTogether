void test_revive() {
    namespace rv = cdmp::revive;
    {   // wire
        const auto d = rv::decode(rv::encode({rv::Type::Revive, 3}));
        CHECK(d && d->type == rv::Type::Revive && d->seq == 3);
        auto b = rv::encode({rv::Type::Up, 1});
        b[0] = 9;
        CHECK(!rv::decode(b));
        CHECK(!rv::decode(rv::encode({rv::Type::Down, 0})));
        CHECK(!rv::decode(std::vector<uint8_t>(4, 0)));
    }
    {   // dead side: settle, match, one at a time, not after own checkpoint revive
        rv::DeadSide d;
        CHECK(!d.accept(1, 100, false));                 // not dead
        const uint32_t s = d.on_dead(1000);
        CHECK(s == 1);
        CHECK(!d.accept(1, 1500, false));                // death screen still opening
        CHECK(!d.accept(2, 5000, false));                // stale / wrong death
        CHECK(!d.accept(1, 5000, true));                 // loading
        CHECK(d.accept(1, 5000, false));
        CHECK(!d.accept(1, 5000 + rv::kAnswerMs - 1, false));  // may still go in: never two at once
        CHECK(d.accept(1, 5000 + rv::kResendMs, false));       // it never went in: their next try counts
        d.on_up();
        d.on_dead(10000);
        d.on_self_revive(12000);
        CHECK(!d.accept(2, 15000, false));               // own checkpoint revive started
        CHECK(!d.accept(2, 12000 + rv::kOwnReviveMs - 1, false));
        CHECK(d.accept(2, 12000 + rv::kOwnReviveMs, false) && !d.self_reviving);  // it never came: the friend's counts
        d.on_self_revive(80000);
        d.sent(81000);                                   // the watchdog gave it up
        CHECK(!d.self_runs(81000) && d.accept(2, 81000 + rv::kAnswerMs, false));
    }
    {   // a save loaded from the death screen: up once its loading screen is over and we are in the world
        rv::DeadSide d;
        d.on_dead(1000);
        CHECK(!d.loaded(true, true) && !d.loaded(false, true));  // not ours: nothing of ours started it
        d.on_self_revive(2000);
        CHECK(!d.loaded(false, true));                   // not begun yet
        CHECK(!d.loaded(true, true) && !d.loaded(false, false));
        CHECK(d.loaded(false, true));
        d.on_up();
        CHECK(!d.loaded(false, true));
        d.on_dead(60000);
        d.on_self_revive(61000);
        CHECK(!d.loaded(false, true));                   // the next death waits for its own
    }
    {   // reviver: range, hold 3 s, hitch cap, resend gap
        rv::Reviver r;
        CHECK(r.step(1.0f, true, 100) == rv::Reviver::Step::None);
        r.on_down(4);
        CHECK(r.step(10.0f, true, 200) == rv::Reviver::Step::OutOfRange);
        CHECK(r.step(2.0f, false, 300) == rv::Reviver::Step::Prompt);
        uint32_t t = 300;
        auto st = rv::Reviver::Step::None;
        for (int i = 0; i < 40 && st != rv::Reviver::Step::Send; ++i) st = r.step(2.0f, true, t += 100);
        CHECK(st == rv::Reviver::Step::Send);
        CHECK(t >= 300 + rv::kHoldMs);
        CHECK(r.step(2.0f, true, t + 100) == rv::Reviver::Step::None);   // just sent
        r.on_down(5);
        CHECK(r.step(2.0f, true, t + 200) == rv::Reviver::Step::Holding);
        CHECK(r.step(2.0f, true, t + 5000) == rv::Reviver::Step::Holding);  // a 4.8 s hitch counts 200 ms
        CHECK(r.progress() < 0.2f);
        r.on_up();
        CHECK(r.step(2.0f, true, t + 5100) == rv::Reviver::Step::None);
    }
}

void test_rescue() {
    namespace rv = cdmp::revive;
    using Act = rv::Rescue::Act;
    using rv::Screen;
    using R = rv::Rescue;
    struct Sim {
        R r;
        rv::Scene s;
        uint32_t t = 1000;
        bool busy = false, held = false;
        std::vector<std::pair<Act, uint32_t>> did;  // and how long after the last mark
        uint32_t mark = 0;
        void press() {
            run(10);
            held = true;
        }
        void run(uint32_t ms) {
            for (uint32_t end = t + ms; t < end; t += 10) {
                if (const Act a = r.step(s, busy, held, t); a != Act::None) did.push_back({a, t - mark});
            }
        }
        void die(Screen screen) {
            s = {true, true, screen != Screen::None, screen, rv::kNoType};
            did.clear();
            mark = t;
        }
        void up(bool over) {
            s = {true, false, over, Screen::None, rv::kNoType};
            did.clear();
            mark = t;
        }
        std::vector<Act> acts() const {
            std::vector<Act> a;
            for (const auto& d : did) a.push_back(d.first);
            return a;
        }
    };
    using Acts = std::vector<Act>;
    Sim fresh;
    fresh.s.valid = true;
    fresh.run(5000);
    CHECK(fresh.did.empty());  // alive, nobody died
    fresh.s.over = true;       // a death scene that is not from a death of ours
    fresh.run(20000);
    CHECK(fresh.did.empty());

    {   // the game's own screen works: left alone however long they think, and after their choice
        Sim m = fresh;
        m.die(Screen::Opening);
        m.run(15000);
        m.s.screen = Screen::Offered;
        m.run(600000);
        CHECK(m.did.empty());
        m.s.screen = Screen::Pressed;
        m.run(2000);
        m.s.pending = 2;
        m.run(20000);  // the checkpoint's loading
        CHECK(m.did.empty());
        m.up(false);
        m.run(3500);
        CHECK(m.did.empty());  // the game ends its scene itself
    }
    {   // no screen: the game's own respawn, then where they lie, twice; no more, and on every death again
        Sim m = fresh;
        for (int death = 0; death < 3; ++death) {
            m.die(Screen::None);
            m.run(120000);
            CHECK((m.acts() == Acts{Act::Respawn, Act::GetUp, Act::GetUp}));
            CHECK(m.did[0].second >= R::kNoScreenMs && m.did[0].second < R::kNoScreenMs + 100);
            CHECK(m.did[1].second - m.did[0].second >= R::kNoScreenMs);
            m.up(false);
            m.run(10000);
        }
        m.die(Screen::None);
        m.run(R::kNoScreenMs + 50);
        m.s.pending = 2;  // the game took it: it has its time
        m.run(R::kLoadingMs - 100);
        CHECK((m.acts() == Acts{Act::Respawn}));
        m.run(200);       // and never finished
        CHECK((m.acts() == Acts{Act::Respawn, Act::GetUp}));
    }
    {   // a loading, or a revive on its way: hands off, and the wait starts anew
        Sim m = fresh;
        m.die(Screen::None);
        m.run(9000);
        m.busy = true;
        m.held = true;
        m.run(60000);
        CHECK(m.did.empty());
        m.busy = m.held = false;
        m.run(9000);
        CHECK(m.did.empty());
        m.run(2000);
        CHECK((m.acts() == Acts{Act::Respawn}));
    }
    {   // the choices never come; a choice that nothing came of
        Sim m = fresh;
        m.die(Screen::Opening);
        m.run(R::kOpeningMs - 100);
        CHECK(m.did.empty());
        m.run(200);
        CHECK((m.acts() == Acts{Act::Respawn}));
        m = fresh;
        m.die(Screen::Offered);
        m.run(20000);
        m.s.screen = Screen::Pressed;
        m.run(R::kPressedMs + 100);
        CHECK((m.acts() == Acts{Act::Respawn}));
        m = fresh;
        m.die(Screen::Offered);
        m.s.pending = 0;  // "here" was asked for and never answered: a second request would be refused
        m.run(R::kHereMs + 100);
        CHECK((m.acts() == Acts{Act::GetUp}));
    }
    {   // we cannot tell, or cannot read: only the button, which is always believed
        Sim m = fresh;
        m.die(Screen::Unknown);
        m.run(R::kNoWayUpMs - 100);
        CHECK(!m.r.no_way_up(m.s, m.t));
        m.run(100000);
        CHECK(m.did.empty() && m.r.no_way_up(m.s, m.t));
        m.held = true;
        m.run(rv::kHoldMs + 100);
        CHECK((m.acts() == Acts{Act::Respawn}));
        m.run(R::kAskGapMs + 100);
        CHECK((m.acts() == Acts{Act::Respawn, Act::GetUp}));
        m = fresh;
        m.die(Screen::Unknown);
        m.press();
        m.run(R::kAskAfterMs + rv::kHoldMs + 100);
        m.held = false;  // asked once, nothing came: the rest without them
        m.run(R::kNoScreenMs + 100);
        CHECK((m.acts() == Acts{Act::Respawn, Act::GetUp}));
        m = fresh;
        m.die(Screen::Unknown);
        m.s.valid = false;
        m.press();
        m.run(R::kAskAfterMs + rv::kHoldMs - 110);
        CHECK(m.did.empty());
        m.run(200);
        CHECK((m.acts() == Acts{Act::GetUp}));
        m = fresh;
        m.held = true;  // over the friend who lies there
        m.die(Screen::Opening);
        m.run(20000);
        CHECK(m.did.empty());  // still the same press: it asks for nothing
        m.held = false;
        m.press();
        m.run(rv::kHoldMs + 100);
        CHECK((m.acts() == Acts{Act::Respawn}));
        m = fresh;
        m.die(Screen::Offered);
        m.press();
        m.run(R::kAskAfterMs + R::kAskOfferedMs - 110);
        CHECK(m.did.empty() && !m.r.no_way_up(m.s, m.t));  // the same button confirms on the game's screen
        m.run(200);
        CHECK((m.acts() == Acts{Act::Respawn}));
    }
    {   // a death that the game shows no more: up, but not at the first look, nor in a loading
        Sim m = fresh;
        m.die(Screen::None);
        m.run(1000);
        CHECK(!m.r.surely_up(m.t));
        m.up(false);
        m.run(R::kSureMs - 100);
        CHECK(!m.r.surely_up(m.t));
        m.busy = true;
        m.run(5000);
        CHECK(!m.r.surely_up(m.t));
        m.busy = false;
        m.run(R::kSureMs + 100);
        CHECK(m.r.surely_up(m.t));
    }
    {   // up by a revive of ours: the scene the game left on is ended within 2 s, else switched off
        Sim m = fresh;
        for (int death = 0; death < 3; ++death) {
            m.die(Screen::Offered);
            m.run(5000);
            m.r.asked = 1;
            m.up(true);
            m.run(600);
            CHECK((m.acts() == Acts{Act::EndScene}));
            m.s.over = false;
            m.run(60000);
            CHECK((m.acts() == Acts{Act::EndScene}));
        }
        m.die(Screen::Offered);
        m.run(5000);
        m.r.asked = 1;
        m.up(true);
        m.run(60000);
        CHECK((m.acts() == Acts{Act::EndScene, Act::EndScene, Act::CloseScreen, Act::CloseScreen}));
        CHECK(m.did[2].second < 3000);
        m.die(Screen::None);  // and the next death is looked after all the same
        CHECK(m.r.step(m.s, false, false, m.t) == Act::None);
        m.run(R::kNoScreenMs + 100);
        CHECK((m.acts() == Acts{Act::Respawn}) && !m.r.asked);
    }
    {   // down again before the scene was ended: nothing of the last death goes on
        Sim m = fresh;
        m.die(Screen::Offered);
        m.run(5000);
        m.r.asked = 1;
        m.up(true);
        m.run(600);
        m.die(Screen::Offered);
        m.run(60000);
        CHECK(m.did.empty());
    }
}
