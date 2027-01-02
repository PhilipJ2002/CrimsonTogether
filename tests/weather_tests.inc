// The guest's game, frame by frame: the engine blends `own`, the host's goes over it.
struct WeatherSim {
    WeatherFollow follow;
    Weather own{}, shown{};
    uint32_t now = 1'000'000, seq = 0;
    bool hold = false;
    bool stuck = false;   // the engine skips its blend: it finds what we left there
    float up = 0;         // how much further its clouds fade, with the camera above them
    float fastest = 0;    // the biggest change in one frame, as a part of the whole range
    bool ours = true;     // the last frame left our own weather alone

    bool hear(const Weather& theirs, const proto::Vec3& at = {}, const std::optional<proto::Vec3>& me = proto::Vec3{}) {
        return follow.take(WeatherEvent{++seq, at, theirs}.encode(), me, now);
    }
    void run(uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 16) {
            now += 16;
            const auto s = follow.step(stuck ? shown : own, hold, up, now);
            const Weather next = s ? *s : stuck ? shown : own;
            for (size_t i = 0; i < kWeatherFields; ++i) {
                const auto& r = kWeatherRange[i];
                fastest = std::max(fastest, std::fabs(next[i] - shown[i]) / (r.max - r.min));
            }
            shown = next;
            ours = !s;
        }
    }
    // The host says the same once a second.
    void run_hearing(uint32_t seconds, const Weather& theirs) {
        for (uint32_t s = 0; s < seconds; ++s) {
            hear(theirs);
            run(1000);
        }
    }
    bool shows(const Weather& w) const {
        for (size_t i = 0; i < kWeatherFields; ++i) {
            if (std::fabs(shown[i] - w[i]) > 1e-4f * (kWeatherRange[i].max - kWeatherRange[i].min)) return false;
        }
        return true;
    }
};

void test_weather() {
    using Why = WeatherFollow::Why;
    // As the game's own formulas make them.
    const Weather clear{0, 0, 0, 0, 2, 0.30f, 5000, 0.007f, 2000, 0.25f, 1};
    const Weather storm{0.8f, 0, 0.8f, 1, 12, 0.70f, 0, 0.05f, 600, 9, 0.7f};
    // A frame of 16 ms at the game's own pace: the weight grows and the host's moves.
    constexpr float kPace = 2 * WeatherFollow::kPerSecond * 0.016f * 1.01f;
    const auto game = [&](const Weather& own) {
        WeatherSim g;
        g.own = g.shown = own;
        g.run(16);  // the game was running before the other player came
        return g;
    };

    {   // wire: what goes in comes out, and nothing else does
        const auto b = WeatherEvent{7, {100, 50, -200}, storm}.encode();
        CHECK(b.size() == WeatherEvent::kSize && b.size() <= proto::kMaxEventPayload);
        const auto e = WeatherEvent::decode(b);
        CHECK(e && e->seq == 7 && e->at.x == 100 && e->at.y == 50 && e->at.z == -200 && e->weather == storm);
        for (size_t n = 0; n <= b.size() + 4; ++n) {
            auto cut = b;
            cut.resize(n);
            CHECK(WeatherEvent::decode(cut).has_value() == (n == b.size()));
        }
        const auto with = [&](size_t i, float v) {
            auto x = b;
            std::memcpy(x.data() + 4 + 4 * i, &v, 4);
            return WeatherEvent::decode(x).has_value();
        };
        const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
        for (size_t i = 0; i < 3 + kWeatherFields; ++i) CHECK(!with(i, nan) && !with(i, inf) && !with(i, -inf));
        for (size_t i = 0; i < kWeatherFields; ++i) {
            const auto& r = kWeatherRange[i];
            CHECK(with(3 + i, r.min) && with(3 + i, r.max));
            CHECK(!with(3 + i, r.min - 0.01f) && !with(3 + i, r.max * 1.01f));
        }
        Weather odd = storm;  // a special weather of the host's: brought into the range, not refused
        odd[kFogBase] = 3000;
        odd[kWind] = -70;
        const auto c = WeatherEvent::decode(WeatherEvent{1, {}, odd}.encode());
        CHECK(c && c->weather[kFogBase] == 2000 && c->weather[kWind] == -60 && c->weather[kRain] == storm[kRain]);
    }
    {   // the host sends a change within a second, everything every five, nothing in between
        Weather starts = clear;
        starts[kRain] = 0.02f;
        CHECK(!weather_due(clear, clear, 4999) && weather_due(clear, clear, 5000));
        CHECK(!weather_due(starts, clear, 999) && weather_due(starts, clear, 1000));
        starts[kRain] = 0.005f;
        CHECK(!weather_due(starts, clear, 1000));
    }
    {   // the change: at the game's pace, all values together, and then exactly the host's
        auto g = game(clear);
        g.run_hearing(16, storm);
        CHECK(g.follow.why() == Why::Show && !g.ours);
        const float part = g.shown[kRain] / storm[kRain];
        CHECK(part > 0.45f && part < 0.51f);
        for (size_t i = 0; i < kWeatherFields; ++i) {
            CHECK(std::fabs((g.shown[i] - clear[i]) - (storm[i] - clear[i]) * part) <=
                  1e-4f * (kWeatherRange[i].max - kWeatherRange[i].min));
        }
        g.run_hearing(20, storm);
        CHECK(g.shows(storm));
        CHECK(g.fastest > 0 && g.fastest <= kPace);

        // No flicker: whatever our own weather does meanwhile, it does not show.
        g.fastest = 0;
        for (int i = 0; i < 100; ++i) {
            g.own = i % 2 ? clear : storm;
            g.own[kFog] = 0.5f;
            g.run(16);
        }
        CHECK(g.shows(storm) && g.fastest < 1e-6f);
        g.own = clear;

        // Seconds without a frame (the game stalls) are not a jump of the weather.
        auto stall = game(clear);
        CHECK(stall.hear(storm));
        stall.now += 5000;
        stall.fastest = 0;
        stall.run(16);
        CHECK(!stall.ours && stall.fastest <= WeatherFollow::kPerSecond * 0.1f * 1.01f);

        // The host's rain stops at its own pace, told in steps: followed without steps.
        Weather theirs = storm;
        g.fastest = 0;
        for (int s = 0; s < 27; ++s) {
            theirs[kRain] = theirs[kDroplets] = std::max(0.0f, theirs[kRain] - WeatherFollow::kPerSecond);
            g.hear(theirs);
            g.run(1000);
            CHECK(std::fabs(g.shown[kRain] - theirs[kRain]) < 0.05f);
        }
        CHECK(g.fastest <= kPace);

        // Lost events: nothing happens for 15 s, then our own comes back, exactly and as gently.
        g.fastest = 0;
        g.run(13900);  // and the second since the last one
        CHECK(g.follow.why() == Why::Show && g.shows(theirs));
        g.run(2000);
        CHECK(g.follow.why() == Why::Silent && !g.ours);
        g.run(34000);
        CHECK(g.ours && g.shown == clear);
        CHECK(g.fastest <= kPace);
    }
    {   // late, repeated and restarted
        auto g = game(clear);
        g.seq = 9;
        CHECK(g.hear(storm));  // 10
        g.run(1000);
        const auto old = [&](uint32_t seq) { return g.follow.take(WeatherEvent{seq, {}, clear}.encode(), proto::Vec3{}, g.now); };
        CHECK(!old(9) && !old(10) && !old(1));
        CHECK(g.follow.theirs() == storm);
        CHECK(old(11));
        g.run(14000);
        CHECK(!old(1));  // still the same game
        g.run(2000);
        CHECK(old(1));  // 16 s of nothing: a new one
        g.run(1000);
        CHECK(old(0xFFFFFFFF) == false && old(2));

        auto w = game(clear);  // the count goes round
        w.seq = 0xFFFFFFFE;
        CHECK(w.hear(storm));
        w.run(1000);
        CHECK(w.hear(storm) && w.seq == 0);
    }
    {   // the two threads read the clock in either order: no frame of silence, no jump
        auto g = game(clear);
        g.run_hearing(40, storm);
        g.now += 30;
        CHECK(g.hear(storm));
        g.now -= 30;
        g.fastest = 0;
        g.run(16);
        CHECK(g.follow.why() == Why::Show && g.shows(storm) && g.fastest < 1e-6f);
    }
    {   // garbage changes nothing, and does not count as hearing from them
        auto g = game(clear);
        g.run_hearing(40, storm);
        auto bad = WeatherEvent{1000, {}, clear}.encode();
        const float nan = std::numeric_limits<float>::quiet_NaN();
        std::memcpy(bad.data() + 16 + 4 * kClouds, &nan, 4);
        for (int s = 0; s < 13; ++s) {
            CHECK(!g.follow.take(bad, proto::Vec3{}, g.now) && !g.follow.take({}, proto::Vec3{}, g.now));
            g.run(1000);
        }
        CHECK(g.shows(storm));
        g.run(2000);
        CHECK(g.follow.why() == Why::Silent);
    }
    {   // a flood of opposite weathers: two a second are taken, and nothing jumps
        auto g = game(clear);
        g.run_hearing(40, storm);
        g.fastest = 0;
        int taken = 0;
        for (int i = 0; i < 1000; ++i) {
            for (int k = 0; k < 5; ++k) taken += g.hear(i % 2 ? clear : storm) ? 1 : 0;
            g.run(16);
        }
        CHECK(taken <= 33);
        CHECK(g.fastest <= kPace);
    }
    {   // far apart each keeps the weather of its own place
        auto g = game(clear);
        const auto at = [&](float m) {
            CHECK(g.hear(storm, {m, 0, 0}));
            g.run(1000);
            return g.follow.why();
        };
        CHECK(at(600) == Why::Far && g.ours);
        CHECK(at(499) == Why::Show && !g.ours);
        CHECK(at(650) == Why::Show);  // not to and fro at the border
        CHECK(at(701) == Why::Far);
        CHECK(at(650) == Why::Far);
        g.run(5000);
        CHECK(g.ours && g.shown == clear);
        CHECK(at(-499) == Why::Show);
        CHECK(at(1e30f) == Why::Far);
        CHECK(at(10) == Why::Show);
        // What falls where they go is not shown here while ours comes back.
        Weather blizzard = storm;
        blizzard[kSnow] = 1;
        CHECK(g.hear(blizzard, {5000, 0, 0}));
        g.run(1000);
        CHECK(g.shown[kSnow] == 0);
        // Up counts as well: islands in the sky.
        CHECK(g.hear(storm, {0, 900, 0}));
        g.run(1000);
        CHECK(g.follow.why() == Why::Far);

        // Our place cannot be read: the last answer stands, and without one nothing is shown.
        auto n = game(clear);
        CHECK(n.hear(storm, {}, std::nullopt));
        n.run(1000);
        CHECK(n.follow.why() == Why::Far && n.ours);
        n.hear(storm);
        n.run(1000);
        n.hear(storm, {}, std::nullopt);
        n.run(1000);
        CHECK(n.follow.why() == Why::Show);
    }
    {   // the same weather already: nothing is touched
        Weather alike = clear;
        alike[kClouds] += 0.04f;
        alike[kWind] += 1.5f;
        auto g = game(clear);
        g.run_hearing(20, alike);
        CHECK(g.follow.why() == Why::Same && g.ours && g.shown == clear);
        for (size_t i : {kRain, kSnow, kWind, kClouds, kFog, kHaze}) {  // each of these is seen
            Weather w = clear;
            w[i] += kWeatherRange[i].visible * 1.1f;
            CHECK(weather_differs(w, clear));
        }
        // Once shown it stays until ours is really like it.
        g.run_hearing(5, storm);
        g.run_hearing(5, alike);
        CHECK(g.follow.why() == Why::Show);
        g.own = alike;
        // The values the game derives do not decide, however far apart.
        g.own[kCloudFade] = 0;
        g.own[kFogBase] = 600;
        g.own[kDropletRate] = 1;
        g.run_hearing(2, alike);
        CHECK(g.follow.why() == Why::Same);
    }
    {   // clouds near a camera above them fade further: by where we are, not where the host is
        for (float up : {0.0f, 1200.0f, 3000.0f}) {
            CHECK(fade_from(0, up) == up && fade_from(5000, up) == 5000);
            CHECK(std::fabs(fade_on_ground(fade_from(1700, up), up) - 1700) < 0.01f);
        }
        auto g = game(clear);
        g.run_hearing(40, storm);
        CHECK(g.shown[kCloudFade] == 0);
        g.up = 3000;  // we climb through them: at once, as in our own weather
        g.run(16);
        CHECK(g.shown[kCloudFade] == 3000 && g.shown[kClouds] == storm[kClouds]);
        g.up = 0;
        g.run(16);
        CHECK(g.shown[kCloudFade] == 0);
    }
    {   // the engine leaves the block alone for a while: ours still comes back
        auto g = game(clear);
        g.run_hearing(40, storm);
        g.stuck = true;
        g.run(60000);
        CHECK(g.ours && g.shown == clear);

        // The game sets its weather by hand: it writes the rain anew and leaves the rest as it finds it.
        auto by_hand = game(clear);
        by_hand.run_hearing(40, storm);
        Weather found = by_hand.shown, wanted = clear;
        for (auto* w : {&found, &wanted}) (*w)[kRain] = (*w)[kDroplets] = 0.3f, (*w)[kDropletRate] = 0.9f;
        const auto left = by_hand.follow.step(found, true, 0, by_hand.now + 16);
        CHECK(left && *left == wanted);
    }
    {   // a loading screen or a cutscene: ours at once, and the host's only after a new event
        auto g = game(clear);
        g.run_hearing(40, storm);
        g.hold = true;
        g.run(16);
        CHECK(g.follow.why() == Why::Held && g.ours && g.shown == clear);
        g.hold = false;
        g.run(1000);
        CHECK(g.follow.why() == Why::Silent && g.ours);
        auto still = game(clear);  // and with an engine that stopped blending
        still.run_hearing(40, storm);
        still.stuck = still.hold = true;
        still.run(32);
        CHECK(still.ours && still.shown == clear);
        g.fastest = 0;
        g.run_hearing(40, storm);
        CHECK(g.shows(storm) && g.fastest <= kPace);
    }
    {   // the game's own report proves our reading, or not
        const auto report = [](float clouds, float fog) {
            const float v[6] = {0.8f, 0, 15, clouds, fog, 12};
            std::vector<uint8_t> b(24);
            std::memcpy(b.data(), v, 24);
            return b;
        };
        const auto agrees = [&](const std::vector<uint8_t>& b, const Weather& w) {
            return weather_report_agrees(b.data(), b.size(), w);
        };
        CHECK(agrees(report(0.70f, 0.09f), storm));  // its fog is the thicker of fog and haze
        CHECK(agrees(report(0.68f, 0.10f), storm));
        Weather hazy = clear;
        hazy[kHaze] = 30;
        CHECK(agrees(report(0.30f, 0.30f), hazy) && !agrees(report(0.30f, 0.007f), hazy));
        hazy[kHaze] = 500;
        CHECK(agrees(report(0.30f, 1), hazy));
        CHECK(!agrees(report(0.30f, 0.09f), storm) && !agrees(report(0.70f, 0.40f), storm));
        CHECK(!agrees(report(std::numeric_limits<float>::quiet_NaN(), 0.09f), storm));
        CHECK(!agrees(report(0.70f, 0.09f), Weather{}));
        auto longer = report(0.70f, 0.09f);
        longer.push_back(0);
        CHECK(!agrees(longer, storm) && !agrees({}, storm));
    }
}
