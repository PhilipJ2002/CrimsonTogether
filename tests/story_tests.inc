// Shared quests (common/story_steps.h): the game's stage messages, the wire, what the host sends and what
// the guest asks of its own server. Included by tests.cpp.

// A message of the game's, as bytes: zeros with these values put in.
struct StoryBytes {
    std::vector<uint8_t> b;
    explicit StoryBytes(size_t n) : b(n) {}
    template <class T>
    StoryBytes& put(size_t at, T v) {
        std::memcpy(b.data() + at, &v, sizeof v);
        return *this;
    }
};

// xorshift32: the same numbers everywhere, and good enough to shake a line with.
struct StoryRng {
    using result_type = uint32_t;
    uint32_t x;
    explicit StoryRng(uint32_t seed) : x(seed * 2654435761u | 1) {}
    static constexpr uint32_t min() { return 1; }
    static constexpr uint32_t max() { return 0xFFFFFFFF; }
    uint32_t operator()() {
        x ^= x << 13, x ^= x >> 17, x ^= x << 5;
        return x;
    }
};

constexpr uint64_t kStoryA = 0x0000'0012'2000'0101, kStoryB = 0x0000'0034'2000'0202;  // stage numbers, one per game
constexpr uint32_t kStoryKey = 1234, kStoryName = 0xABCD1234;

story::Msg story_start(uint64_t id, uint32_t key = kStoryKey, uint32_t name = kStoryName) {
    return {.what = story::What::Start, .id = id, .key = key, .name = name};
}
story::Msg story_moved(uint64_t id, uint32_t state, uint32_t branch = 0xFFFFFFFF) {
    return {.what = story::What::Moved, .id = id, .state = state, .number = branch};
}
story::Msg story_msg(story::What what, uint64_t id, uint32_t number = 0, uint8_t a = 0) {
    return {.what = what, .id = id, .number = number, .a = a};
}
story::Msg story_event(story::What what, uint64_t id, uint32_t state, uint32_t number, uint8_t on = 1) {
    return {.what = what, .id = id, .state = state, .number = number, .a = on};
}
story::Step story_step(uint32_t seq, story::Kind kind, uint32_t state, uint32_t number) {
    return {.run = 7, .seq = seq, .kind = kind, .key = kStoryKey, .name = kStoryName, .state = state, .number = number};
}

// One player's game: a stage whose server answers like the real one, and our side of it.
struct StoryGame {
    uint64_t id;
    story::Stages stages;
    story::Host host;
    story::Guest guest;
    uint32_t state = 0, now = 1000;
    bool settled = true;  // steps count as fitting for long enough, and our own client had its turn (story::Guest)
    bool gets_in = true;  // our requests find a packet of the client to go in with
    std::set<uint32_t> on;
    // The same chart for both: where a branch leads.
    static uint32_t leads_to(uint32_t state, uint32_t branch) { return (state * 3 + branch + 1) % 11; }

    explicit StoryGame(uint64_t stage_id) : id(stage_id) {
        host.on = true;
        own(story_start(id));
        own(story_moved(id, 0));
    }
    void own(const story::Msg& m) {
        host.on_own(m, stages, now);
        guest.on_own(m, stages, now);
        stages.apply(m, now);
    }
    // The server's part: what it says to a request.
    void event(uint32_t number) {
        if (on.insert(number).second) own(story_event(story::What::Event, id, state, number));
    }
    void branch(uint32_t number) {
        own(story_msg(story::What::Taken, id, number));
        state = leads_to(state, number);
        on.clear();
        own(story_moved(id, state, number));
    }
    // The real client's.
    void do_event(uint32_t number) {
        own(story_event(story::What::AskEvent, id, state, number));
        event(number);
    }
    void do_branch(uint32_t number) {
        own(story_msg(story::What::AskBranch, id, number));
        branch(number);
    }
    // The guest's loop; every request it makes.
    std::vector<story::Msg> loop(const char* blocked = nullptr) {
        std::vector<story::Msg> asks;
        guest.tick(stages, blocked, now);
        for (auto& q : guest.queue) q.fits_ms += settled ? story::Guest::kSettleMs : 0;
        for (auto& s : stages.all) s.since_ms = settled ? now - 2 * story::kMaxStayedMs : s.since_ms;
        while (const auto m = guest.next(stages, blocked, now)) {
            asks.push_back(*m);
            if (gets_in) guest.went_in(*m, stages, now);
        }
        return asks;
    }
    bool said(story::Note::What what, const char* why = nullptr) const {
        const auto has = [&](const std::vector<story::Note>& notes) {
            return std::any_of(notes.begin(), notes.end(),
                               [&](const story::Note& n) { return n.what == what && (!why || n.why == why); });
        };
        return has(host.notes) || has(guest.notes);
    }
    std::vector<story::Step> sent() {
        std::vector<story::Step> out;
        while (const auto b = host.take()) {
            const auto s = story::decode(*b);
            CHECK(s);
            if (s) out.push_back(*s);
        }
        return out;
    }
};

void test_story_layouts() {
    using story::What;
    {   // The game's messages: every field where 1.0.0.4090 has it.
        const auto start = story::read(What::Start, StoryBytes(0x92).put(0, uint8_t{4}).put(9, kStoryA).put(0x1B, kStoryName).put(0x1F, kStoryKey).b);
        CHECK(start && start->id == kStoryA && start->name == kStoryName && start->key == kStoryKey);
        const auto ask_event = story::read(What::AskEvent, StoryBytes(17).put(0, kStoryA).put(8, 3u).put(12, 5u).put(16, uint8_t{1}).b);
        CHECK(ask_event && ask_event->id == kStoryA && ask_event->state == 3 && ask_event->number == 5 && ask_event->a == 1);
        const auto event = story::read(What::Event, StoryBytes(30).put(0, uint8_t{4}).put(5, kStoryA).put(13, 3u).put(17, 5u).put(21, uint8_t{1}).b);
        CHECK(event && event->id == kStoryA && event->state == 3 && event->number == 5 && event->a == 1);
        const auto ask = story::read(What::AskBranch, StoryBytes(14).put(0, kStoryA).put(8, 2u).put(12, uint8_t{1}).b);
        CHECK(ask && ask->id == kStoryA && ask->number == 2 && ask->a == 1 && ask->b == 0);
        const auto taken = story::read(What::Taken, StoryBytes(18 + 11).put(0, uint8_t{4}).put(5, kStoryA).put(13, 2u).b);
        CHECK(taken && taken->id == kStoryA && taken->number == 2);
        const auto moved = story::read(What::Moved, StoryBytes(21 + 16).put(0, uint8_t{4}).put(5, kStoryA).put(13, 4u).put(17, 2u).b);
        CHECK(moved && moved->id == kStoryA && moved->state == 4 && moved->number == 2);
        const auto refused = story::read(What::Refused, StoryBytes(12).put(0, 0xA01'0001u).put(4, kStoryA).b);
        CHECK(refused && refused->id == kStoryA);
        const auto without_wait = story::read(What::NoWait, StoryBytes(16).put(4, kStoryA).put(12, 0xFFFFFFFFu).b);
        CHECK(without_wait && without_wait->id == kStoryA);
        const auto failed = story::read(What::Failed, StoryBytes(17 + 4).put(0, uint8_t{4}).put(5, kStoryA).put(13, 6u).b);
        CHECK(failed && failed->id == kStoryA && failed->number == 6);
        const auto ended = story::read(What::Ended, StoryBytes(17).put(4, kStoryA).put(16, uint8_t{1}).b);
        CHECK(ended && ended->id == kStoryA && ended->a == 1);
        const auto end = story::read(What::AskEnd, StoryBytes(8).put(0, kStoryA).b);
        CHECK(end && end->id == kStoryA);
    }
    {   // Another size is another message: nothing is read from it. Nor from a stage number the game rejects.
        const std::pair<What, size_t> wrong[] = {
            {What::Start, 0x5B},    {What::AskEvent, 16},  {What::AskEvent, 18}, {What::Event, 21},  {What::Event, 23},
            {What::AskBranch, 13},  {What::AskBranch, 15}, {What::AskEnd, 7},    {What::AskEnd, 9},  {What::Taken, 17},
            {What::Taken, 19},      {What::Moved, 20},     {What::Moved, 22},    {What::Refused, 8}, {What::Refused, 16},
            {What::NoWait, 12},     {What::NoWait, 20},
            {What::Failed, 16},     {What::Failed, 18},    {What::Ended, 16},    {What::Ended, 18},  {What::Ended, 0},
        };
        for (const auto& [what, size] : wrong) {
            StoryBytes m(size);
            std::fill(m.b.begin(), m.b.end(), uint8_t{0x11});
            if (size) m.b[0] = 4;
            CHECK(!story::read(what, m.b));
        }
        // Nor from a part of a longer one: its numbers may be another part's.
        const std::pair<What, size_t> lists[] = {
            {What::Start, 0x5C}, {What::Event, 22}, {What::Taken, 18}, {What::Moved, 21}, {What::Failed, 17}};
        for (const auto& [what, size] : lists) {
            StoryBytes m(size);
            std::fill(m.b.begin(), m.b.end(), uint8_t{0x11});
            for (const int part : {0, 1, 2, 3, 5}) CHECK(!story::read(what, m.put(0, static_cast<uint8_t>(part)).b));
            CHECK(story::read(what, m.put(0, uint8_t{4}).b));
        }
        CHECK(!story::read(What::AskEnd, StoryBytes(8).put(0, 0x0000'0012'2000'0000).b));
    }
    {   // The requests, back to the game's own bytes.
        const auto event = StoryBytes(17).put(0, kStoryB).put(8, 3u).put(12, 5u).put(16, uint8_t{1}).b;
        const auto branch = StoryBytes(14).put(0, kStoryB).put(8, 2u).put(12, uint8_t{1}).put(13, uint8_t{1}).b;
        const auto end = StoryBytes(8).put(0, kStoryB).b;
        CHECK(story::payload_of(*story::read(What::AskEvent, event)) == event);
        CHECK(story::payload_of(*story::read(What::AskBranch, branch)) == branch);
        CHECK(story::payload_of(*story::read(What::AskEnd, end)) == end);
    }
}

void test_story_wire() {
    using story::Kind;
    story::Step branch = story_step(9, Kind::Branch, 3, 2);
    branch.a = true, branch.ended = true, branch.took_ms = 4567, branch.stayed_ms = 89012, branch.attempt = 3;
    story::Step event = story_step(10, Kind::Event, 4, 1);
    event.over = true, event.attempt = 0xFFFFFFFF;
    const auto b = story::encode(branch), e = story::encode(event);
    CHECK(b.size() == story::kBranchSize && e.size() == story::kEventSize);
    const auto b2 = story::decode(b), e2 = story::decode(e);
    CHECK(b2 && b2->run == 7 && b2->seq == 9 && b2->kind == Kind::Branch && b2->key == kStoryKey &&
          b2->name == kStoryName && b2->state == 3 && b2->number == 2 && !b2->over && b2->a && !b2->b && b2->ended && b2->took_ms == 4567 &&
          b2->stayed_ms == 89012 && b2->attempt == 3);
    CHECK(e2 && e2->seq == 10 && e2->kind == Kind::Event && e2->state == 4 && e2->number == 1 && e2->over && !e2->ended && e2->attempt == 0xFFFFFFFF);
    // From the peer: any other size, kind or value is refused.
    for (size_t n = 0; n < 50; ++n) {
        auto cut = b;
        cut.resize(n);
        CHECK(!!story::decode(cut) == (n == story::kBranchSize));
    }
    const auto with = [](std::vector<uint8_t> m, size_t at, auto v) {
        std::memcpy(m.data() + at, &v, sizeof v);
        return m;
    };
    CHECK(!story::decode(with(e, 8, uint8_t{2})) && !story::decode(with(b, 8, uint8_t{1})) && !story::decode(with(b, 8, uint8_t{3})));
    for (const size_t at : {0, 4, 9, 13}) CHECK(!story::decode(with(b, at, 0u)));                     // run, seq, key, name
    for (const size_t at : {17, 21}) {                                                               // state, number
        CHECK(!story::decode(with(b, at, story::kMaxNumber)) && !story::decode(with(b, at, 0xFFFFFFFFu)));
        CHECK(story::decode(with(b, at, story::kMaxNumber - 1)));
    }
    for (const size_t at : {25, 30, 31, 32}) CHECK(!story::decode(with(b, at, uint8_t{2})));
    CHECK(!story::decode(with(e, 25, uint8_t{2})) && !story::decode(with(b, 33, story::kMaxTookMs + 1)));
    CHECK(!story::decode(with(b, 37, story::kMaxStayedMs + 1)) && story::decode(with(b, 37, story::kMaxStayedMs)));
    StoryRng rng(4090);
    for (int i = 0; i < 20000; ++i) {
        std::vector<uint8_t> junk(rng() % 50);
        for (auto& x : junk) x = static_cast<uint8_t>(rng());
        const auto s = story::decode(junk);
        if (s) CHECK(s->state < story::kMaxNumber && s->number < story::kMaxNumber && s->took_ms <= story::kMaxTookMs &&
                     s->stayed_ms <= story::kMaxStayedMs && s->key);
    }
}

void test_story_stages() {
    using story::What;
    const story::Step about = story_step(1, story::Kind::Branch, 0, 0);
    const char* why = nullptr;
    {   // For how long it has been in its state: our game may stand still meanwhile.
        story::Stages s;
        s.apply(story_start(kStoryA), 900);
        s.apply(story_moved(kStoryA, 0), 1000);
        s.apply(story_event(What::Event, kStoryA, 0, 5), 2000);
        CHECK(s.all[0].since_ms == 1000);
        s.paused(100, 3000);
        CHECK(s.all[0].since_ms == 1100);
        s.paused(5000, 3000);
        CHECK(s.all[0].since_ms == 3000);
        s.apply(story_moved(kStoryA, 0), 4000);  // round to the same one
        CHECK(s.all[0].since_ms == 4000);
    }
    {   // A scene with no key in the stage table is none of ours; the first state comes right after the start.
        story::Stages s;
        for (const uint32_t no_key : {0u, 0xFFFFFFFFu}) {
            s.apply(story_start(kStoryA, no_key), 0);
            CHECK(!s.by_id(kStoryA));
        }
        s.apply(story_start(kStoryA), 0);
        CHECK(s.find(about, why) == s.by_id(kStoryA) && s.by_id(kStoryA)->state == story::kUnknown);
        s.apply(story_moved(kStoryA, 0), 0);
        CHECK(s.by_id(kStoryA)->state == 0 && s.by_id(kStoryA)->path.empty());
        s.apply(story_moved(kStoryA, 5, 1), 0);
        s.apply(story_moved(kStoryA, 2, 1), 0);
        CHECK(s.by_id(kStoryA)->state == 2 && (s.by_id(kStoryA)->path == std::vector<uint32_t>{0, 5}));
        // Back to 5 (it failed, and starts over from there): 2 lies ahead again.
        s.apply(story_moved(kStoryA, 5), 0);
        CHECK(s.by_id(kStoryA)->state == 5 && s.by_id(kStoryA)->path == std::vector<uint32_t>{0});
        s.apply({.what = What::Ended, .id = kStoryA}, 0);
        CHECK(!s.find(about, why) && why == story::kNotHere);
    }
    {   // Which events are on belongs to the state.
        story::Stages s;
        s.apply(story_start(kStoryA), 0);
        s.apply(story_event(What::Event, kStoryA, 3, 1), 0);  // names the state too
        CHECK(s.by_id(kStoryA)->state == 3 && s.by_id(kStoryA)->on.contains(1));
        s.apply(story_event(What::Event, kStoryA, 3, 1, 0), 0);
        CHECK(!s.by_id(kStoryA)->on.contains(1));
        s.apply(story_event(What::Event, kStoryA, 3, 2), 0);
        s.apply(story_moved(kStoryA, 4, 0), 0);
        CHECK(s.by_id(kStoryA)->on.empty());
    }
    {   // A branch is under way from its request: for long once accepted, else only until an answer would have come.
        story::Stages s;
        s.apply(story_start(kStoryA), 0);
        const story::Stage& stage = s.all.front();
        s.apply(story_msg(What::AskBranch, kStoryA, 1), 1000);
        CHECK(stage.busy(1000 + story::kAnswerMs - 1) && !stage.busy(1000 + story::kAnswerMs));
        s.apply(story_msg(What::Taken, kStoryA, 1), 2000);
        s.apply(story_msg(What::AskBranch, kStoryA, 2), 3000);  // about another one: the first goes on
        s.apply(story_msg(What::Refused, kStoryA), 3000);
        CHECK(stage.busy(2000 + story::kMaxTookMs - 1) && !stage.busy(2000 + story::kMaxTookMs));
        s.apply(story_moved(kStoryA, 1, 1), 4000);
        CHECK(!stage.busy(4000));
    }
    {   // The same quest under another number: after loading a save the old one is silent and the new one counts;
        // two that both go on are not told apart, so neither.
        story::Stages s;
        s.apply(story_start(kStoryA), 0);
        s.apply(story_moved(kStoryA, 4), 0);
        s.apply(story_start(kStoryB), 0);
        s.apply(story_moved(kStoryB, 0), 0);
        CHECK(s.find(about, why) == s.by_id(kStoryB));
        s.apply(story_moved(kStoryA, 5, 0), 0);
        CHECK(!s.find(about, why) && why == story::kTwice);
        s.apply({.what = What::Ended, .id = kStoryA}, 0);
        CHECK(s.find(about, why) == s.by_id(kStoryB));
    }
    {   // One that came to its end is over until it starts again; one that broke off is not.
        story::Stages s;
        s.apply(story_start(kStoryA), 0);
        s.apply(story_msg(What::Ended, kStoryA, 0, 1), 0);
        CHECK(s.finished.empty());
        s.apply(story_start(kStoryA), 0);
        s.apply(story_msg(What::Ended, kStoryA), 0);
        CHECK(s.finished.contains(kStoryKey));
        s.apply(story_start(kStoryB), 0);
        CHECK(s.finished.empty());
        for (uint32_t i = 1; i < 6000; ++i) s.apply(story_start(i, i), 0), s.apply(story_msg(What::Ended, i), 0);
        CHECK(!s.finished.empty() && s.finished.size() <= story::Stages::kMaxFinished);
    }
    {   // A number that means another stage here; and the map does not grow for ever.
        story::Stages s;
        s.apply(story_start(kStoryA, kStoryKey, 0x5555), 0);
        CHECK(!s.find(about, why) && why == story::kOtherStage);
        for (uint32_t i = 1; i < 3000; ++i) s.apply(story_start(i, i), 0);
        CHECK(s.all.size() == story::Stages::kMax && s.by_id(2999) && !s.by_id(1));
        for (uint32_t i = 0; i < 1000; ++i) s.apply(story_moved(2999, i), 0);
        CHECK(s.by_id(2999)->path.size() == story::Stages::kMaxPath);
    }
}

void test_story_host() {
    using story::Kind;
    using story::What;
    using NoteWhat = story::Note::What;
    {   // An event goes out when our server says it is on, a branch once the stage has moved: with the state it
        // was asked in. The number of the stage in our game stays here.
        StoryGame g(kStoryA);
        g.own(story_event(What::AskEvent, kStoryA, 0, 3));
        CHECK(g.sent().empty());
        g.own(story_event(What::Event, kStoryA, 0, 3));
        const auto one = g.sent();
        CHECK(one.size() == 1 && one[0].kind == Kind::Event && one[0].state == 0 && one[0].number == 3 && one[0].seq == 1);
        CHECK(one[0].key == kStoryKey && one[0].name == kStoryName && one[0].run != 0);
        g.own({.what = What::AskBranch, .id = kStoryA, .number = 2, .a = 1, .b = 0});
        g.own(story_msg(What::Taken, kStoryA, 2));
        CHECK(g.sent().empty());  // accepted, but it may still be a failure
        g.now += 1500;
        g.own(story_msg(What::AskEnd, kStoryA));
        g.now += 500;
        g.own(story_moved(kStoryA, 6, 2));
        const auto two = g.sent();
        CHECK(two.size() == 1 && two[0].kind == Kind::Branch && two[0].state == 0 && two[0].number == 2 && two[0].seq == 2);
        CHECK(two[0].a && !two[0].b && two[0].ended && two[0].took_ms == 2000 && two[0].run == one[0].run);
        // The next one was asked in the new state, and the server ended its wait by itself.
        g.do_branch(1);
        const auto three = g.sent();
        CHECK(three.size() == 1 && three[0].state == 6 && !three[0].ended && three[0].seq == 3);
    }
    {   // Not sent: switched off, never confirmed, refused, a failure, another way, given up by the game.
        StoryGame g(kStoryA);
        g.own(story_event(What::AskEvent, kStoryA, 0, 3, 0));
        g.own(story_event(What::Event, kStoryA, 0, 3, 0));
        g.own(story_event(What::Event, kStoryA, 0, 4));  // nobody asked for it
        g.own(story_event(What::AskEvent, kStoryA, 0, 3));
        g.now += story::kAnswerMs;
        g.host.tick(g.stages, g.now);
        g.own(story_event(What::Event, kStoryA, 0, 3));
        g.own(story_moved(kStoryA, 0, 0));  // the server's own
        const auto ask = [&] {
            g.own(story_msg(What::AskBranch, kStoryA, 1));
        };
        ask();
        g.own({.what = What::Refused, .id = kStoryA});
        CHECK(g.said(NoteWhat::NotSent, story::kSaidNo));
        ask();
        g.own(story_msg(What::Taken, kStoryA, 1));
        g.own(story_msg(What::Failed, kStoryA, 1));
        CHECK(g.said(NoteWhat::NotSent, story::kFailure));
        ask();
        g.own(story_msg(What::Taken, kStoryA, 1));
        g.own(story_moved(kStoryA, 4, 2));
        CHECK(g.said(NoteWhat::NotSent, story::kOtherWay));
        ask();
        g.now += story::kAnswerMs;
        g.host.tick(g.stages, g.now);
        CHECK(g.said(NoteWhat::NotSent, story::kNoAnswer));
        ask();
        g.own(story_msg(What::Taken, kStoryA, 1));
        g.own(story_msg(What::Ended, kStoryA, 0, 1));  // reason 1: broken off
        CHECK(g.sent().empty() && g.host.waits.empty() && !g.said(NoteWhat::Sent));
        // And nothing about a stage that is not one of the game's table.
        g.own(story_msg(What::AskBranch, kStoryB, 1));
        g.own(story_msg(What::Taken, kStoryB, 1));
        g.own(story_moved(kStoryB, 1, 1));
        CHECK(g.sent().empty() && g.host.waits.empty());
    }
    {   // "Nothing waits there" answers our client's request to end a wait, not the branch it asked for meanwhile.
        StoryGame g(kStoryA);
        g.own(story_msg(What::AskEnd, kStoryA));
        g.own(story_msg(What::AskBranch, kStoryA, 1));
        g.own(story_msg(What::NoWait, kStoryA));
        g.branch(1);
        CHECK(g.sent().size() == 1);
    }
    {   // The last step ends the stage: reason 0.
        StoryGame g(kStoryA);
        g.own(story_msg(What::AskBranch, kStoryA, 1));
        g.own(story_msg(What::Taken, kStoryA, 1));
        g.own(story_msg(What::Ended, kStoryA, 0, 0));
        const auto s = g.sent();
        CHECK(s.size() == 1 && s[0].number == 1 && s[0].state == 0);
    }
    {   // In the order asked: an event our server never answers is out once it answers a later request; a stage
        // that waits does not hold up another.
        StoryGame g(kStoryA);
        g.own(story_start(kStoryB, 77, 88));
        g.own(story_moved(kStoryB, 0));
        g.own(story_event(What::AskEvent, kStoryA, 0, 1));  // refused: silence
        g.own(story_event(What::AskEvent, kStoryA, 0, 2));
        g.own(story_msg(What::AskBranch, kStoryB, 5));
        g.own(story_msg(What::Taken, kStoryB, 5));          // a long cutscene there
        g.own(story_event(What::Event, kStoryA, 0, 2));
        const auto s = g.sent();
        CHECK(s.size() == 1 && s[0].key == kStoryKey && s[0].number == 2);
        g.own(story_moved(kStoryB, 1, 5));
        CHECK(g.sent().size() == 1);
    }
    {   // An event still without its answer goes before the branch that came after it.
        StoryGame g(kStoryA);
        g.own(story_event(What::AskEvent, kStoryA, 0, 1));
        g.own(story_event(What::Event, kStoryA, 0, 1));
        g.own(story_msg(What::AskBranch, kStoryA, 1));
        g.own(story_msg(What::AskBranch, kStoryA, 2));  // the client changed its mind before any answer
        g.own(story_msg(What::Taken, kStoryA, 2));
        g.own(story_msg(What::AskBranch, kStoryA, 3));  // too late: 2 is under way
        g.own(story_moved(kStoryA, 1, 2));
        const auto s = g.sent();
        CHECK(s.size() == 2 && s[0].kind == Kind::Event && s[1].kind == Kind::Branch && s[1].number == 2);
    }
    {   // Where the stage is must be known; a boss fight's stage and one that runs twice stay out.
        StoryGame g(kStoryA);
        g.own(story_start(kStoryB, 77, 88));
        g.own(story_msg(What::AskBranch, kStoryB, 0));
        g.own(story_msg(What::Taken, kStoryB, 0));
        g.own(story_moved(kStoryB, 1, 0));
        CHECK(g.sent().empty() && g.said(NoteWhat::NotSent, story::kStateUnknown));
        g.stages.boss.insert(kStoryName);
        g.do_branch(0);
        CHECK(g.sent().empty() && g.said(NoteWhat::NotSent, story::kBoss));
        g.stages.boss.clear();
        g.host.notes.clear();
        g.own(story_start(999));
        g.do_branch(0);
        CHECK(g.sent().empty() && g.said(NoteWhat::NotSent, story::kTwice));
    }
    const auto seqs = [](const std::vector<story::Step>& steps) {
        std::vector<uint32_t> out;
        for (const auto& s : steps) out.push_back(s.seq);
        return out;
    };
    using Seqs = std::vector<uint32_t>;
    const auto again = [](StoryGame& g) {
        g.now += story::Host::kAgainMs;
        g.host.tick(g.stages, g.now);
        return g.sent();
    };
    {   // What our running quests went through is kept from the first moment, shared or not: all of it goes out
        // when sharing starts and again every while, in order, and what is new in between once.
        StoryGame g(kStoryA);
        g.host.on = false;
        g.do_event(4);
        g.do_branch(1);
        g.own(story_start(kStoryB, 77, 88));
        g.own(story_moved(kStoryB, 0));
        g.own(story_msg(What::AskBranch, kStoryB, 1));
        g.own(story_msg(What::Taken, kStoryB, 1));
        g.own(story_msg(What::Ended, kStoryB));  // over just before we shared: the guest may be there still
        g.host.on = true;
        const auto first = g.sent();
        CHECK(seqs(first) == (Seqs{1, 2, 3}) && !first[0].over && !first[1].over && first[2].over);
        g.host.tick(g.stages, g.now);  // (the first time counts from never)
        g.sent();
        g.do_branch(2);
        CHECK(seqs(g.sent()) == Seqs{4});
        g.now += 1000;
        g.host.tick(g.stages, g.now);
        CHECK(g.sent().empty());
        const auto all = again(g);
        CHECK(seqs(all) == (Seqs{1, 2, 3, 4}) && all[1].state == first[1].state && all[0].run == first[0].run);
        // Off again: not in what comes later. What ended goes on being sent for some minutes, and says so.
        g.do_event(6);
        CHECK(seqs(g.sent()) == Seqs{5});
        g.own(story_event(What::Event, kStoryA, g.state, 6, 0));
        CHECK(seqs(again(g)) == (Seqs{1, 2, 3, 4}));
        g.own(story_msg(What::AskBranch, kStoryA, 0));
        g.own(story_msg(What::Taken, kStoryA, 0));
        g.own(story_msg(What::Ended, kStoryA));
        g.host.tick(g.stages, g.now);  // at once: it must not count as long ago
        CHECK(seqs(g.sent()) == Seqs{6});
        const auto over = again(g);
        CHECK(seqs(over) == (Seqs{1, 2, 3, 4, 6}));
        for (const auto& s : over) CHECK(s.over);
        g.now += story::Host::kEndedMs;
        g.host.tick(g.stages, g.now);
        CHECK(g.sent().empty() && g.host.book.empty());
    }
    {   // One that broke off (10: an older save is loaded) leads nowhere: what is not out yet goes once.
        StoryGame g(kStoryA);
        g.do_branch(1);
        g.sent();
        g.do_branch(1);
        g.own(story_msg(What::Ended, kStoryA, 0, 10));
        const auto last = g.sent();
        CHECK(seqs(last) == Seqs{2} && !last[0].over && again(g).empty() && g.host.book.empty());
    }
    {   // A fight. A named guard in the battle of a quest is no boss, however long we fight: that battle goes on for
        // both. A boss's AI says when its next phase is due: that stage each game plays itself, and only that one.
        constexpr uint32_t guard = 0xB0100001, boss = 0xB0100002, wolf = 0xB0100003;
        StoryGame g(kStoryA);
        g.own(story_start(kStoryB, 77, 88));
        g.own(story_moved(kStoryB, 0));
        g.stages.loaded(guard, kStoryName);
        g.stages.loaded(wolf, 0);
        g.do_branch(0);
        CHECK(g.sent().size() == 1 && !g.stages.ai_leads(wolf) && g.stages.boss.empty());
        g.stages.loaded(boss, 88);
        CHECK(g.stages.ai_leads(boss) == 88u && !g.stages.ai_leads(boss));  // new only once
        const auto other = [&](uint32_t to) {
            g.own(story_msg(What::AskBranch, kStoryB, 1));
            g.own(story_msg(What::Taken, kStoryB, 1));
            g.own(story_moved(kStoryB, to, 1));
        };
        other(1);
        CHECK(g.sent().empty() && g.said(NoteWhat::NotSent, story::kBoss));
        g.do_branch(0);
        CHECK(g.sent().size() == 1);
        // It is known from its first phase on: what went out before is not sent again.
        g.own(story_start(999, 78, 89));
        g.own(story_moved(999, 0));
        g.own(story_msg(What::AskBranch, 999, 1));
        g.own(story_msg(What::Taken, 999, 1));
        g.own(story_moved(999, 1, 1));
        CHECK(g.sent().size() == 1 && again(g).size() == 3);
        g.stages.loaded(guard, 89);  // the same number, another character
        CHECK(g.stages.ai_leads(guard) == 89u && again(g).size() == 2);
        g.stages.loaded(boss, 0);
        g.stages.boss.clear();
        CHECK(!g.stages.ai_leads(boss));
        for (uint32_t i = 1; i < 3000; ++i) g.stages.loaded(i, i);
        CHECK(g.stages.named.size() <= story::Stages::kMax && g.stages.named.contains(2999));
    }
    {   // 4090: where a load names its stage is not known, so the names of the running ones are looked for in it.
        constexpr uint32_t boss = 0xB0100002;
        StoryGame g(kStoryA);
        g.own(story_start(kStoryB, 77, 0x1234ABCD));
        std::vector<uint8_t> load(64, 0);
        g.stages.loaded(boss, 0, load);
        size_t at = 0;
        CHECK(!g.stages.ai_leads(boss, &at) && g.stages.unread.contains(boss));
        const uint32_t name = 0x1234ABCD;
        std::memcpy(load.data() + 21, &name, 4);
        g.stages.loaded(boss, 0, load);
        CHECK(g.stages.ai_leads(boss, &at) == name && at == 21 && g.stages.boss.contains(name));
        CHECK(!g.stages.ai_leads(boss) && !g.stages.unread.contains(boss));  // new only once
        // Two running stages named in one load: neither.
        const uint32_t other = 0x55667788;
        g.own(story_start(999, 78, other));
        std::memcpy(load.data() + 40, &other, 4);
        g.stages.boss.clear();
        g.stages.loaded(boss, 0, load);
        CHECK(!g.stages.ai_leads(boss) && g.stages.boss.empty());
        g.stages.loaded(boss, 0);
        CHECK(!g.stages.unread.contains(boss));
    }
    {   // A quest that begins again (a save was loaded): what it went through before is over. Sharing that stops
        // and starts again sends all of it again.
        StoryGame g(kStoryA);
        g.do_branch(1);
        g.sent();
        g.do_branch(1);  // not out yet when it begins again: it still goes, once
        g.id = kStoryB, g.state = 0;
        g.own(story_start(kStoryB));
        g.own(story_moved(kStoryB, 0));
        g.do_branch(2);
        CHECK(seqs(g.sent()) == (Seqs{2, 3}) && seqs(again(g)) == Seqs{3});
        g.host.stop();
        g.do_branch(0);
        g.host.on = true;
        CHECK(seqs(g.sent()) == (Seqs{3, 4}));
    }
    {   // Back where the quest was before (another try): it goes out as it happens, but what led round to there is
        // not sent again later. A guest who only joins then, and is there too, is not taken round once more.
        StoryGame g(kStoryA), guest(kStoryB);
        const auto move = [&](StoryGame& in, uint32_t to, uint32_t branch) {
            in.own(story_msg(What::AskBranch, in.id, branch));
            in.own(story_msg(What::Taken, in.id, branch));
            in.own(story_moved(in.id, in.state = to, branch));
        };
        move(g, 1, 0);
        CHECK(seqs(g.sent()) == Seqs{1});
        g.do_event(5);
        move(g, 2, 0);
        move(g, 1, 1);  // round
        CHECK(seqs(g.sent()) == (Seqs{2, 3, 4}) && seqs(again(g)) == Seqs{1});
        move(g, 2, 0);
        g.sent();
        const auto all = again(g);
        CHECK(seqs(all) == (Seqs{1, 5}));
        move(guest, 1, 0);
        move(guest, 2, 0);
        for (const auto& s : all) guest.guest.on_step(s);
        CHECK(guest.loop().empty() && guest.guest.queue.empty());
        // A move of the server's own that leads back counts the same; one that changes nothing does not.
        g.do_event(6);
        g.sent();
        g.own(story_moved(kStoryA, 2));
        CHECK(seqs(again(g)) == (Seqs{1, 5, 6}));
        g.own(story_moved(kStoryA, 1));
        CHECK(seqs(again(g)) == Seqs{1});
    }
    {   // A stage that goes round in one state (12-31: a lap every 17 s): each lap goes out, but only the newest is
        // kept, here and by a guest who is not on that quest, and no other step makes room for the laps.
        StoryGame g(kStoryA);
        story::Guest away;
        g.do_event(7);
        for (const auto& s : g.sent()) away.on_step(s);
        for (uint32_t i = 0; i < story::Host::kMaxBook; ++i) {
            g.own(story_msg(What::AskBranch, kStoryA, 1));
            g.own(story_msg(What::Taken, kStoryA, 1));
            g.own(story_moved(kStoryA, 0, 1));
            g.on.clear();
            g.do_event(3);
            const auto lap = g.sent();
            CHECK(lap.size() == 2 && lap[0].kind == Kind::Branch && lap[1].number == 3);
            for (const auto& s : lap) away.on_step(s);
            away.tick({}, nullptr, g.now += 100);
        }
        const auto kept = again(g);
        CHECK(kept.size() == 3 && kept[0].seq == 1 && kept[1].seq == g.host.seq - 1 && kept[2].seq == g.host.seq);
        CHECK(away.queue.size() == 3 && away.queue[1].step.seq == g.host.seq - 1 && away.queue[2].step.seq == g.host.seq);
        CHECK(std::none_of(away.notes.begin(), away.notes.end(),
                           [](const story::Note& n) { return n.why == story::kTooMany; }));
    }
    {   // Bounded, whatever the game does.
        StoryGame g(kStoryA);
        for (uint32_t i = 0; i < 1000; ++i) g.own(story_event(What::AskEvent, kStoryA, 0, i));
        CHECK(g.host.waits.size() == story::Host::kMaxWaits);
        for (uint32_t i = 0; i < 1000; ++i) {
            g.do_event(i);
            if (i % 100 == 0) g.host.take();
        }
        const auto s = g.sent();
        CHECK(g.host.book.size() == story::Host::kMaxBook && g.host.seq == 1000 && s.back().seq == 1000);
        CHECK(s.size() == story::Host::kMaxBook && again(g).front().seq == 1001 - story::Host::kMaxBook);
    }
    {   // Those of a quest that is over make room first, also when one that runs has older ones.
        StoryGame g(kStoryA);
        g.do_event(0);
        g.own(story_start(kStoryB, 77, 88));
        g.own(story_moved(kStoryB, 0));
        for (uint32_t i = 0; i + 1 < story::Host::kMaxBook; ++i) {
            g.own(story_event(What::AskEvent, kStoryB, 0, i));
            g.own(story_event(What::Event, kStoryB, 0, i));
        }
        g.own(story_msg(What::Ended, kStoryB));
        for (uint32_t i = 1; i < 10; ++i) g.do_event(i);
        CHECK(g.host.book.size() == story::Host::kMaxBook && g.host.book.front().step.seq == 1);
        CHECK(g.host.book[1].step.seq == 11 && g.host.book[1].ended_ms);
    }
}

void test_story_guest() {
    using story::Kind;
    using story::What;
    using NoteWhat = story::Note::What;
    {   // In the very state: asked of our own server, with our own number for the stage. Once.
        StoryGame g(kStoryB);
        auto step = story_step(1, Kind::Branch, 0, 2);
        step.a = true;
        g.guest.on_step(step);
        const auto asks = g.loop();
        CHECK(asks.size() == 1 && asks[0].what == What::AskBranch && asks[0].id == kStoryB && asks[0].number == 2 &&
              asks[0].a == 1 && asks[0].b == 0);
        g.now += 100;
        CHECK(g.loop().empty());
        g.branch(2);
        CHECK(g.said(NoteWhat::Done) && g.guest.asked.empty());
        g.guest.on_step(step);  // the same message again
        g.now += 100;
        CHECK(g.loop().empty() && g.guest.queue.empty());
    }
    {   // Not there yet: it waits, and goes when we get there. Events and the branch after them, in order.
        StoryGame g(kStoryB);
        const uint32_t next = StoryGame::leads_to(0, 1);
        g.guest.on_step(story_step(1, Kind::Event, next, 5));
        g.guest.on_step(story_step(2, Kind::Event, next, 6));
        g.guest.on_step(story_step(3, Kind::Branch, next, 0));
        CHECK(g.loop().empty());
        g.now += 1000;
        CHECK(g.loop().empty());
        g.now += 1000;
        CHECK(g.loop().empty() && g.said(NoteWhat::Waits, story::kNotYet));
        g.do_branch(1);
        g.now += 10;
        const auto asks = g.loop();
        CHECK(asks.size() == 3 && asks[0].what == What::AskEvent && asks[0].state == next && asks[0].number == 5 &&
              asks[0].a == 1 && asks[1].number == 6 && asks[2].what == What::AskBranch && asks[2].number == 0);
        g.event(5);
        g.event(6);
        g.branch(0);
        CHECK(g.guest.asked.empty() && g.guest.notes.size() == 4);
    }
    {   // Past it, by our own play or because the host's later steps say so: dropped at once, the rest goes on.
        StoryGame g(kStoryB);
        g.do_branch(1);
        const uint32_t here = g.state;
        g.guest.on_step(story_step(1, Kind::Branch, 0, 1));
        g.guest.on_step(story_step(2, Kind::Event, 9, 1));  // we never were at 9, and the host left it for here
        g.guest.on_step(story_step(3, Kind::Branch, here, 4));
        const auto asks = g.loop();
        CHECK(asks.size() == 1 && asks[0].number == 4 && g.said(NoteWhat::Dropped, story::kPast));
        CHECK(g.guest.queue.empty());
    }
    {   // What does not fit waits however long it takes. That our story is at another point is said once, and not
        // while something else holds the steps up.
        StoryGame g(kStoryB);
        const auto pass = [&](uint32_t ms, const char* blocked) {
            for (uint32_t t = 0; t < ms; t += 500) {
                g.now += 500;
                CHECK(g.loop(blocked).empty());
            }
        };
        g.guest.on_step(story_step(1, Kind::Event, 9, 0));  // an event alone says little
        g.loop();
        pass(story::Guest::kElsewhereMs * 2, nullptr);
        CHECK(!g.said(NoteWhat::Elsewhere));
        auto other = story_step(2, Kind::Branch, 9, 0);
        other.key = 77;
        g.guest.on_step(other);
        pass(story::Guest::kElsewhereMs * 2, "a boss fight");
        CHECK(!g.said(NoteWhat::Elsewhere));
        pass(story::Guest::kElsewhereMs - 1000, nullptr);
        CHECK(!g.said(NoteWhat::Elsewhere));
        auto together = g;  // a step of theirs that happens here shows it is not so
        together.guest.on_step(story_step(3, Kind::Branch, 0, 0));
        together.guest.on_step(story_step(4, Kind::Event, 9, 1));
        together.guest.queue.pop_front();  // (the event at 9 is in the way)
        CHECK(together.loop().size() == 1);
        together.branch(0);
        together.now += story::Guest::kElsewhereMs;
        together.loop();
        CHECK(!together.said(NoteWhat::Elsewhere));
        pass(1000, nullptr);
        CHECK(g.said(NoteWhat::Elsewhere, story::kNotHere));
        g.guest.on_step(story_step(3, Kind::Branch, 9, 1));
        pass(3600'000, nullptr);
        CHECK(g.guest.queue.size() == 3);
        CHECK(std::count_if(g.guest.notes.begin(), g.guest.notes.end(),
                            [](const story::Note& n) { return n.what == NoteWhat::Elsewhere; }) == 1);
    }
    {   // Also when what waits first for a stage is an event: only that one is given a reason, and a branch waits too.
        StoryGame g(kStoryB);
        g.guest.on_step(story_step(1, Kind::Event, 9, 0));
        g.guest.on_step(story_step(2, Kind::Branch, 9, 0));
        for (uint32_t t = 0; t < story::Guest::kElsewhereMs + 1000; t += 500) {
            g.now += 500;
            CHECK(g.loop().empty());
        }
        CHECK(g.said(NoteWhat::Elsewhere, story::kNotYet));
    }
    {   // Held up (a boss fight, a cutscene, loading, dead): nothing is asked until it is over.
        StoryGame g(kStoryB);
        g.guest.on_step(story_step(1, Kind::Branch, 0, 2));
        for (int i = 0; i < 100; ++i) {
            g.now += 100;
            CHECK(g.loop("a cutscene").empty());
        }
        CHECK(std::count_if(g.guest.notes.begin(), g.guest.notes.end(),
                            [](const story::Note& n) { return n.what == NoteWhat::Waits; }) == 1);
        CHECK(g.loop().size() == 1);
        // Said only of a step that would go in otherwise, and nothing is left out meanwhile.
        StoryGame other(kStoryB);
        other.own(story_moved(kStoryB, 5));
        other.guest.on_step(story_step(1, Kind::Branch, 0, 1));
        other.guest.on_step(story_step(2, Kind::Branch, 9, 1));
        CHECK(other.loop("loading").empty() && other.guest.notes.empty() && other.guest.queue.size() == 2);
    }
    {   // One branch of a stage at a time, ours or our own client's; what our server refuses or does not answer is
        // said once and never asked again.
        StoryGame g(kStoryB);
        g.guest.on_step(story_step(1, Kind::Branch, 0, 2));
        g.guest.on_step(story_step(2, Kind::Branch, 0, 3));
        CHECK(g.loop().size() == 1);
        g.now += 100;
        CHECK(g.loop().empty());
        g.own({.what = What::Refused, .id = kStoryB});
        CHECK(g.said(NoteWhat::Refused, story::kSaidNo));
        const auto second = g.loop();
        CHECK(second.size() == 1 && second[0].number == 3);
        g.now += story::kAnswerMs;
        CHECK(g.loop().empty() && g.said(NoteWhat::Refused, story::kNoAnswer));
        for (int i = 0; i < 200; ++i) {
            g.now += 100;
            CHECK(g.loop().empty());
        }
        CHECK(g.guest.notes.size() == 2);
        g.own(story_msg(What::AskBranch, kStoryB, 5));  // our own client's
        g.guest.on_step(story_step(3, Kind::Branch, 0, 4));
        g.now += 100;
        CHECK(g.loop().empty());
        g.own({.what = What::Refused, .id = kStoryB});
        CHECK(g.loop().size() == 1);
    }
    {   // While ours is under way (its cutscene plays), where our stage is says nothing about the steps after it: in
        // a quest that comes round to here again they would look past.
        StoryGame g(kStoryB);
        g.guest.on_step(story_step(1, Kind::Branch, 0, 2));
        g.guest.on_step(story_step(2, Kind::Branch, 5, 1));
        g.guest.on_step(story_step(3, Kind::Branch, 0, 3));
        CHECK(g.loop().size() == 1);
        g.own(story_msg(What::Taken, kStoryB, 2));
        g.now += 100;
        CHECK(g.loop().empty() && g.guest.queue.size() == 2);
        g.own(story_moved(kStoryB, 5, 2));
        const auto asks = g.loop();
        CHECK(asks.size() == 1 && asks[0].number == 1);
    }
    {   // Our own client's, and no answer to it: a refusal may be silent, and does not hold the host's step up.
        StoryGame g(kStoryB);
        g.own(story_msg(What::AskBranch, kStoryB, 5));
        g.guest.on_step(story_step(1, Kind::Branch, 0, 2));
        g.now += story::kAnswerMs - 1;
        CHECK(g.loop().empty());
        g.now += 1;
        CHECK(g.loop().size() == 1);
    }
    {   // An event that is on here already is not asked for; one that is not answered is over too.
        StoryGame g(kStoryB);
        g.do_event(5);
        g.guest.on_step(story_step(1, Kind::Event, 0, 5));
        CHECK(g.loop().empty() && g.said(NoteWhat::Dropped, story::kAlreadyOn));
        g.guest.on_step(story_step(2, Kind::Event, 0, 6));
        CHECK(g.loop().size() == 1);
        g.now += story::kAnswerMs;
        CHECK(g.loop().empty() && g.guest.asked.empty() && g.said(NoteWhat::Refused, story::kNoAnswer));
    }
    {   // Another stage under that number, one that runs twice, a boss fight's own: dropped, and said why. A quest
        // we are not on waits, and so does one whose state is not known.
        StoryGame g(kStoryB);
        auto other = story_step(1, Kind::Branch, 0, 0);
        other.name = 5;
        g.guest.on_step(other);
        CHECK(g.loop().empty() && g.said(NoteWhat::Dropped, story::kOtherStage));
        g.stages.boss.insert(kStoryName);
        g.guest.on_step(story_step(2, Kind::Branch, 0, 0));
        CHECK(g.loop().empty() && g.said(NoteWhat::Dropped, story::kBoss));
        g.stages.boss.clear();
        g.own(story_start(kStoryA));
        g.own(story_moved(kStoryB, 0));
        g.guest.on_step(story_step(3, Kind::Branch, 0, 0));
        CHECK(g.loop().empty() && g.said(NoteWhat::Dropped, story::kTwice));
        g.own(story_msg(What::Ended, kStoryB, 0, 1));
        g.guest.on_step(story_step(4, Kind::Branch, 0, 0));
        CHECK(g.loop().empty() && g.guest.queue.size() == 1);  // kStoryA is active, its state not seen yet
        g.own(story_msg(What::Ended, kStoryA, 0, 1));
        CHECK(g.loop().empty() && g.guest.queue.size() == 1);  // broken off: not on it now
        g.own(story_start(kStoryA));
        g.own(story_moved(kStoryA, 0));
        CHECK(g.loop().size() == 1);
    }
    {   // Our own quest came to its end first: what the host still sends of it is past.
        StoryGame g(kStoryB);
        g.guest.on_step(story_step(1, Kind::Branch, 9, 0));
        g.own(story_msg(What::Ended, kStoryB));
        CHECK(g.loop().empty() && g.guest.queue.empty() && g.said(NoteWhat::Dropped, story::kPast));
    }
    {   // The host sends its steps again and again: what was asked or left out is not looked at twice, until our
        // own quest begins again (we loaded an older save).
        StoryGame g(kStoryB);
        const uint32_t next = StoryGame::leads_to(0, 1);
        const auto again = [&] {
            g.guest.on_step(story_step(1, Kind::Branch, 0, 1));
            g.guest.on_step(story_step(2, Kind::Branch, next, 0));
            g.guest.on_step(story_step(3, Kind::Event, 9, 0));
        };
        again();
        CHECK(g.loop().size() == 1);
        g.branch(1);
        CHECK(g.loop().size() == 1);
        g.own({.what = What::Refused, .id = kStoryB});
        for (int i = 0; i < 50; ++i) {
            again();
            g.now += 1000;
            CHECK(g.loop().empty() && g.guest.queue.size() == 1);
        }
        g.id = kStoryA, g.state = 0;
        g.own(story_start(kStoryA));
        g.own(story_moved(kStoryA, 0));
        again();
        CHECK(g.guest.queue.size() == 3 && g.guest.queue[0].step.seq == 1 && g.guest.queue[2].step.seq == 3);
        const auto asks = g.loop();
        CHECK(asks.size() == 1 && asks[0].id == kStoryA && asks[0].number == 1);
        // Sharing stops and starts again: what still waited is taken anew, what was asked is not.
        g.branch(1);
        g.guest.stop();
        again();
        CHECK(g.guest.queue.size() == 2 && g.guest.queue[0].step.seq == 2);
    }
    {   // Too far from the host is said, except of a way our own game has gone before: a lap is no news.
        StoryGame g(kStoryB);
        g.own(story_msg(What::AskBranch, kStoryB, 1));
        g.own(story_msg(What::Taken, kStoryB, 1));
        g.own(story_moved(kStoryB, 0, 1));  // round in the same state
        g.guest.on_step(story_step(1, Kind::Branch, 0, 1));  // theirs of the lap we made
        g.guest.on_step(story_step(2, Kind::Branch, 0, 1));  // and of one we have not made yet
        CHECK(g.loop(story::kTooFar).empty() && g.guest.queue.size() == 1 && !g.said(NoteWhat::Waits));
        g.guest.queue.clear();
        g.guest.on_step(story_step(3, Kind::Branch, 0, 2));  // a way we never went
        CHECK(g.loop(story::kTooFar).empty() && g.said(NoteWhat::Waits, story::kTooFar));
    }
    {   // A way out and back between two laps: they are not merged, or our own first lap would take that way along.
        StoryGame g(kStoryB);
        g.own(story_msg(What::Ended, kStoryB, 0, 1));                // not on that quest now
        g.guest.on_step(story_step(1, Kind::Branch, 0, 0));  // round in state 0
        g.guest.on_step(story_step(2, Kind::Branch, 0, 1));  // out
        g.guest.on_step(story_step(3, Kind::Branch, 2, 1));  // and back
        g.guest.on_step(story_step(4, Kind::Branch, 0, 0));  // round again
        CHECK(g.loop().empty() && g.guest.queue.size() == 4);
        g.own(story_start(kStoryB));
        g.own(story_moved(kStoryB, 0));
        g.own(story_msg(What::AskBranch, kStoryB, 0));  // we go round ourselves
        g.own(story_msg(What::Taken, kStoryB, 0));
        g.own(story_moved(kStoryB, 0, 0));
        CHECK(g.guest.queue.size() == 3 && g.guest.queue[0].step.seq == 2 && g.guest.queue[1].step.seq == 3);
    }
    {   // A lap that took an earlier one's place has a later seq than the event behind it: our own lap leaves that
        // event, also when the mod asked for the lap before and it did not go in.
        for (const bool tried : {false, true}) {
            StoryGame g(kStoryB);
            g.own(story_msg(What::Ended, kStoryB, 0, 1));        // not on that quest now
            g.guest.on_step(story_step(2, Kind::Branch, 0, 0));  // round in state 0
            g.guest.on_step(story_step(3, Kind::Event, 0, 5));
            g.guest.on_step(story_step(8, Kind::Branch, 0, 0));  // round again
            CHECK(g.loop().empty() && g.guest.queue.size() == 2 && g.guest.queue[0].step.seq == 8);
            g.own(story_start(kStoryB));
            g.own(story_moved(kStoryB, 0));
            if (tried) {
                g.gets_in = false;
                CHECK(g.loop().size() == 1);
                g.now += story::kAnswerMs;
                const auto again = g.loop();
                CHECK(again.size() == 1 && again[0].what == What::AskBranch);
                g.now += story::kAnswerMs;
                g.guest.tick(g.stages, "a cutscene", g.now);  // taken back, and not asked for once more
                CHECK(g.guest.asked.empty() && g.guest.queue.size() == 2 && g.guest.queue[0].step.seq == 8);
                g.gets_in = true;
            }
            g.own(story_msg(What::AskBranch, kStoryB, 0));  // we go round ourselves
            g.own(story_msg(What::Taken, kStoryB, 0));
            g.own(story_moved(kStoryB, 0, 0));
            CHECK(g.guest.queue.size() == 1 && g.guest.queue[0].step.seq == 3);
            const auto asks = g.loop();
            CHECK(asks.size() == 1 && asks[0].what == What::AskEvent && asks[0].number == 5);
        }
    }
    {   // Late, twice, lost, and a host that began again.
        StoryGame g(kStoryB);
        g.guest.on_step(story_step(5, Kind::Event, 9, 1));
        g.guest.on_step(story_step(4, Kind::Event, 9, 2));
        g.guest.on_step(story_step(5, Kind::Event, 9, 1));
        g.guest.on_step(story_step(8, Kind::Event, 9, 3));
        CHECK(g.guest.queue.size() == 3 && g.guest.queue[0].step.seq == 4 && g.guest.queue[2].step.seq == 8);
        auto again = story_step(1, Kind::Event, 0, 1);
        again.run = 8;
        g.guest.on_step(again);
        CHECK(g.guest.queue.size() == 1 && g.loop().size() == 1);
    }
    {   // Bounded: how many wait, and how many go in per second.
        StoryGame g(kStoryB);
        for (uint32_t i = 1; i <= 9000; ++i) g.guest.on_step(story_step(i, Kind::Event, 0, i % 4000));
        CHECK(g.guest.queue.size() == story::Guest::kMaxQueue && g.said(NoteWhat::Dropped, story::kTooMany));
        CHECK(g.guest.known.size() <= story::Guest::kMaxKnown && g.guest.queue.back().step.seq == 9000);
        size_t asked = 0;
        for (int i = 0; i < 40; ++i) {
            asked += g.loop().size();
            g.now += 25;
        }
        CHECK(asked == story::Guest::kMaxPerSecond);
    }
    {   // It could not go in: again, and still the first of its stage.
        StoryGame g(kStoryB);
        g.gets_in = false;
        g.guest.on_step(story_step(1, Kind::Branch, 0, 2));
        g.guest.on_step(story_step(2, Kind::Branch, 0, 3));
        const auto first = g.loop();
        CHECK(first.size() == 1 && first[0].number == 2);
        g.guest.not_sent(first[0]);
        CHECK(g.guest.asked.empty() && g.guest.queue.size() == 2);
        const auto again = g.loop();
        CHECK(again.size() == 1 && again[0].number == 2);
    }
    {   // It was handed over, but no packet of our client came by to go in with (standing still, in a menu), and by
        // now it never will: that is no refusal. Asked again, and nothing of that stage overtakes it.
        StoryGame g(kStoryB);
        g.gets_in = false;
        g.guest.on_step(story_step(1, Kind::Event, 0, 0));
        g.guest.on_step(story_step(2, Kind::Event, 0, 6));
        g.guest.on_step(story_step(3, Kind::Branch, 0, 2));
        const auto lost = g.loop();
        g.guest.not_sent(story_msg(What::AskEnd, kStoryB));  // not about it
        CHECK(lost.size() == 1 && lost[0].number == 0);
        g.own(story_msg(What::AskBranch, kStoryB, 7));
        g.own({.what = What::Refused, .id = kStoryB});  // our own client's: ours has not gone in
        g.now += story::kAnswerMs - 1;
        CHECK(g.loop().empty());
        g.now += 1;
        g.gets_in = true;
        const auto asks = g.loop();
        CHECK(asks.size() == 3 && asks[0].number == 0 && asks[1].number == 6 && asks[2].what == What::AskBranch);
        CHECK(!g.said(NoteWhat::Refused));
        g.now += story::kAnswerMs;
        CHECK(g.loop().empty() && g.guest.queue.empty() && g.said(NoteWhat::Refused, story::kNoAnswer));  // it went in
    }
    {   // Lost on its way in while sharing stopped: asked again when it is back. What went in is not.
        for (const bool in : {false, true}) {
            StoryGame g(kStoryB);
            g.gets_in = in;
            g.guest.on_step(story_step(1, Kind::Branch, 0, 2));
            CHECK(g.loop().size() == 1);
            g.guest.stop();
            g.guest.on_step(story_step(1, Kind::Branch, 0, 2));  // back at once: the first may still go in
            g.now += 2000;
            g.gets_in = true;
            CHECK(g.loop().empty());
            g.now += story::kAnswerMs;
            CHECK(g.loop().size() == (in ? 0u : 1u) && g.loop().empty());
        }
    }
    {   // A branch goes in only when our stage has been in its state for a while: our own client may just be about
        // to do the same, and the request would then count for the next state. An event names its state.
        StoryGame g(kStoryB);
        g.settled = g.gets_in = false;
        g.guest.on_step(story_step(1, Kind::Event, 0, 5));
        g.guest.on_step(story_step(2, Kind::Branch, 0, 1));
        auto last = story_step(3, Kind::Branch, StoryGame::leads_to(0, 1), 2);
        last.stayed_ms = 2000;
        g.guest.on_step(last);
        CHECK(g.loop().size() == 1);
        const auto quiet = [&](uint32_t ms, const char* blocked = nullptr) {
            for (uint32_t t = 0; t < ms; t += 100) {
                g.now += 100;
                CHECK(g.loop(blocked).empty());
            }
        };
        g.event(5);
        quiet(story::Guest::kSettleMs - 100);
        g.do_branch(1);  // our own client did it first; and here it may do so as long as theirs took, and a while
        quiet(last.stayed_ms + story::Guest::kOursFirstMs - 100);
        CHECK(g.said(NoteWhat::Dropped, story::kPast));
        g.now += 100;
        const auto asks = g.loop();
        CHECK(asks.size() == 1 && asks[0].number == 2);
        // As it goes in our stage must still be there; our own client may have been quicker.
        auto there = g;
        there.guest.went_in(asks[0], there.stages, there.now);
        CHECK(!there.said(NoteWhat::Late));
        there.own(story_moved(kStoryB, 7, 0));  // or after it went in, and before our server came to it
        CHECK(there.said(NoteWhat::Late));
        auto quicker = g;
        quicker.own(story_msg(What::AskBranch, kStoryB, 0));
        quicker.guest.went_in(asks[0], quicker.stages, quicker.now);
        CHECK(quicker.said(NoteWhat::Late));
        auto gone = g;
        gone.stages.apply(story_moved(kStoryB, 7, 0), gone.now);
        gone.guest.went_in(asks[0], gone.stages, gone.now);
        CHECK(gone.said(NoteWhat::Late));
        // Time in which something else held it up does not count.
        g.guest.not_sent(asks[0]);
        quiet(500);
        quiet(3000, "a cutscene");
        quiet(story::Guest::kSettleMs - 100);
        g.now += 100;
        CHECK(g.loop().size() == 1);
    }
}

void test_story_waits_for_the_client() {
    using story::What;
    auto step = story_step(1, story::Kind::Branch, 0, 2);
    step.b = true, step.ended = true, step.took_ms = 4000;
    const auto accepted = [&] {
        StoryGame g(kStoryB);
        g.guest.on_step(step);
        CHECK(g.loop().size() == 1);
        g.own(story_msg(What::Taken, kStoryB, 2));
        return g;
    };
    {   // The host's client ended that wait: so do we, after as long, and once; also far from the host. In a
        // cutscene of our own only after so long that it cannot be one.
        auto g = accepted();
        g.now += 4000 + story::Guest::kEndMarginMs - 1;
        CHECK(g.loop("too far").empty());
        g.now += 1;
        CHECK(g.loop(story::kInScene).empty());
        auto stuck = g;
        stuck.now += story::kMaxTookMs;
        CHECK(stuck.loop(story::kInScene).size() == 1);
        const auto asks = g.loop("too far");
        CHECK(asks.size() == 1 && asks[0].what == What::AskEnd && asks[0].id == kStoryB);
        g.guest.not_sent(asks[0]);  // it could not go in: again
        CHECK(g.loop().size() == 1 && g.loop().empty());
        // Lost on its way in, or the server passed over it (a cutscene of its own): again until the quest moves.
        for (int i = 0; i < 3; ++i) {
            g.now += story::kAnswerMs - 1;
            CHECK(g.loop().empty());
            g.now += 1;
            CHECK(g.loop().size() == 1);
        }
        g.own(story_moved(kStoryB, 6, 2));
        CHECK(g.said(story::Note::What::Done) && g.guest.asked.empty());
        g.now += story::kAnswerMs;
        CHECK(g.loop().empty());
    }
    {   // Our own client ended it: nothing to do. Nor if the host's server did, not its client.
        auto g = accepted();
        g.own(story_msg(What::AskEnd, kStoryB));
        g.now += 10000;
        CHECK(g.loop().empty());
        step.b = step.ended = false;
        auto other = accepted();
        other.now += 10000;
        CHECK(other.loop().empty());
        other.now += story::Guest::kMovedMs;
        CHECK(other.loop().empty() && other.said(story::Note::What::Refused, story::kNotMoved));
        step.b = step.ended = true;
    }
    {   // A refusal while ours waits is about something else: the quest must not stay put.
        auto g = accepted();
        g.own({.what = What::Refused, .id = kStoryB});
        g.now += 10000;
        CHECK(g.loop().size() == 1);
    }
    {   // Nor is a refusal from before ours went in: it is taken all the same, and then waits for us.
        StoryGame g(kStoryB);
        g.gets_in = false;
        g.guest.on_step(step);
        const auto ask = g.loop();
        CHECK(ask.size() == 1);
        g.own(story_msg(What::AskBranch, kStoryB, 5));
        g.own({.what = What::Refused, .id = kStoryB});
        g.guest.went_in(ask[0], g.stages, g.now);
        g.own(story_msg(What::Taken, kStoryB, 2));
        g.now += 10000;
        CHECK(g.loop().size() == 1 && !g.said(story::Note::What::Refused));
    }
    {   // Our stage moved otherwise just before our server came to ours: it may take it for the new state, and then
        // that waits for us.
        StoryGame g(kStoryB);
        g.guest.on_step(step);
        CHECK(g.loop().size() == 1);
        g.own(story_moved(kStoryB, 3, 1));
        g.own(story_msg(What::Taken, kStoryB, 2));
        g.now += 10000;
        const auto asks = g.loop();
        CHECK(asks.size() == 1 && asks[0].what == What::AskEnd && g.said(story::Note::What::Late));
    }
    {   // No answer we could read: it may wait all the same. Nor does it take the host's client to have ended it.
        // The server says whether it did. Never while a branch of our own client's waits: that is not ours to end.
        for (const bool a : {true, false}) {
            StoryGame g(kStoryB);
            auto flagged = story_step(1, story::Kind::Branch, 0, 2);
            flagged.a = a, flagged.b = !a;
            g.guest.on_step(flagged);
            CHECK(g.loop().size() == 1);
            auto theirs = g;
            theirs.own(story_msg(What::Taken, kStoryB, 7));
            theirs.now += story::kAnswerMs;
            CHECK(theirs.loop().empty());
            g.now += story::kAnswerMs;
            const auto asks = g.loop();
            CHECK(asks.size() == 1 && asks[0].what == What::AskEnd && asks[0].id == kStoryB);
            g.guest.on_step(story_step(2, story::Kind::Branch, 0, 3));  // not before that is clear
            CHECK(g.loop().empty() && !g.said(story::Note::What::Refused));
            auto waited = g;
            waited.own(story_moved(kStoryB, 6, 2));
            CHECK(waited.said(story::Note::What::Done) && waited.guest.asked.empty());
            g.own(story_msg(What::NoWait, kStoryB));
            CHECK(g.said(story::Note::What::Refused, story::kNoAnswer));
            const auto next = g.loop();
            CHECK(next.size() == 1 && next[0].what == What::AskBranch && next[0].number == 3);
            g.own(story_msg(What::NoWait, kStoryB));  // about our own client's: we did not ask
            CHECK(g.guest.asked.size() == 1);
        }
    }
    {   // Sharing stops meanwhile: at once, accepted already or not, and until it is settled. Nothing else is asked.
        for (const bool taken : {true, false}) {
            StoryGame g(kStoryB);
            g.guest.on_step(step);
            CHECK(g.loop().size() == 1);
            if (taken) g.own(story_msg(What::Taken, kStoryB, 2));
            g.guest.on_step(story_step(2, story::Kind::Event, 0, 1));
            g.guest.stop();
            const auto next_end = [&] { return g.guest.next_end(g.stages, g.now); };
            const auto end = next_end();
            CHECK(end && end->what == What::AskEnd && end->id == kStoryB && !next_end() && g.guest.queue.empty());
            g.guest.not_sent(*end);
            CHECK(next_end() && !next_end());
            g.now += story::kAnswerMs;
            CHECK(next_end() && !next_end());
            auto never = g;
            never.now += story::Guest::kMovedMs;
            CHECK(!never.guest.next_end(never.stages, never.now));
            g.own(taken ? story_moved(kStoryB, 6, 2) : story_msg(What::NoWait, kStoryB));
            g.now += story::kAnswerMs;
            CHECK(!next_end() && g.guest.asked.empty());
        }
        {   // It goes in only after sharing stopped: ended then, and not before there is anything to end.
            StoryGame g(kStoryB);
            g.gets_in = false;
            g.guest.on_step(step);
            const auto ask = g.loop();
            g.guest.stop();
            CHECK(ask.size() == 1 && !g.guest.next_end(g.stages, g.now));
            g.guest.went_in(ask[0], g.stages, g.now);
            CHECK(g.guest.next_end(g.stages, g.now));
        }
        auto g = accepted();
        g.own(story_msg(What::AskEnd, kStoryB));  // our own client did
        g.guest.stop();
        CHECK(!g.guest.next_end(g.stages, g.now));
    }
}

// Two whole games on a quest of stages 50, 51, 52..., each a row of branches of which the last one ends it, with a link
// that comes and goes. The guest's player only looks on.
struct StoryQuest {
    static constexpr uint32_t kSteps = 3;
    struct Game {
        story::Stages stages;
        story::Host host;
        story::Guest guest;
        uint64_t id = 0;  // 0: on no stage
        uint32_t key = 0, state = 0;
        uint32_t steps() const { return key * kSteps + state; }  // how far in the quest
    };
    Game host, guest;
    uint32_t now = 1000, lag_ms = 0;
    uint64_t ids = 0x1000;
    bool linked = true;
    bool goes_on = true;            // the guest's game begins the next stage once one is over,
    bool early = false;             // or a moment before
    const char* blocked = nullptr;  // why the guest may ask nothing
    size_t asked = 0;
    std::deque<std::pair<uint32_t, std::vector<uint8_t>>> line;

    void own(Game& g, const story::Msg& m, bool from_save = false) {
        g.host.on_own(m, g.stages, now);
        g.guest.on_own(m, g.stages, now, from_save);
        g.stages.apply(m, now);
        if (!linked) g.host.tick(g.stages, now);
    }
    void start(Game& g, uint32_t key, uint32_t state = 0, bool from_save = false) {
        g.id = ++ids, g.key = key, g.state = state;
        own(g, story_start(g.id, key, key + 7), from_save);
        own(g, story_moved(g.id, state), from_save);
    }
    // Its server takes the branch.
    void take(Game& g) {
        const uint64_t id = g.id;
        own(g, story_msg(story::What::Taken, id));
        if (++g.state < kSteps) return own(g, story_moved(id, g.state, 0));
        g.id = 0, ++g.key, g.state = 0;
        if (early && &g == &guest) start(g, g.key);
        own(g, story_msg(story::What::Ended, id));
    }
    // The player does the next step, or a whole stage.
    void play(Game& g) {
        own(g, story_msg(story::What::AskBranch, g.id));
        take(g);
    }
    void play_stage(uint32_t key, uint32_t each_ms = 5000) {
        start(host, key);
        for (uint32_t i = 0; i < kSteps; ++i) pass(each_ms), play(host);
    }
    void pass(uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 100) {
            now += 100;
            if (!linked) continue;
            host.host.on = true;
            host.host.tick(host.stages, now);
            while (auto b = host.host.take()) line.emplace_back(now + lag_ms, std::move(*b));
            for (; !line.empty() && now >= line.front().first; line.pop_front()) {
                const auto s = story::decode(line.front().second);
                CHECK(s);
                if (s) guest.guest.on_step(*s);
            }
            guest.guest.tick(guest.stages, blocked, now);
            while (const auto m = guest.guest.next(guest.stages, blocked, now)) {
                CHECK(!blocked && m->what == story::What::AskBranch && m->id == guest.id);
                guest.guest.went_in(*m, guest.stages, now);
                ++asked;
                take(guest);
                if (!guest.id && goes_on) start(guest, guest.key);
            }
        }
    }
    void drop() { linked = host.host.on = false, line.clear(), host.host.stop(), guest.guest.stop(); }
    void restart(Game& g, uint32_t key, uint32_t state) {
        drop();
        g = {};
        start(g, key, state);
    }
    bool said(story::Note::What what) const {
        return std::any_of(guest.guest.notes.begin(), guest.guest.notes.end(),
                           [&](const story::Note& n) { return n.what == what; });
    }
};

// The end of a stage, when the link or a game goes just then; and what the host did long ago.
void test_story_ends() {
    using NoteWhat = story::Note::What;
    enum { Waiting, InFlight, GuestGone, GuestGoneFar };
    for (const int when : {Waiting, InFlight, GuestGone, GuestGoneFar}) {  // the link is gone around the last step
        StoryQuest q;
        q.start(q.guest, 50);
        if (when == InFlight) q.lag_ms = 500;
        q.start(q.host, 50);
        q.play(q.host);
        q.pass(3000);
        CHECK(q.guest.state == 1);
        q.play(q.host);
        if (when != InFlight) q.blocked = "loading";
        q.pass(when == InFlight ? 2000 : 300);
        q.play(q.host);
        q.pass(300);
        CHECK(q.guest.key == 50 && q.host.key == 51);
        if (when == GuestGone) q.restart(q.guest, 50, 0);
        else if (when == GuestGoneFar) q.restart(q.guest, 51, 0);  // its save was a step ahead of the messages
        else q.drop();
        q.pass(240'000);
        q.linked = true, q.blocked = nullptr;
        q.pass(60'000);
        CHECK(q.guest.key == 51 && q.guest.state == 0 && !q.said(NoteWhat::Elsewhere));
        q.start(q.host, 51);
        q.play(q.host);
        q.pass(3000);
        CHECK(q.guest.steps() == q.host.steps());
        q.play(q.host);
        q.play(q.host);
        q.pass(story::Host::kEndedMs + story::Guest::kUnheardMs + 60'000);
        CHECK(q.guest.key == 52 && !q.said(NoteWhat::Elsewhere) && q.guest.guest.queue.empty() && q.host.host.book.empty());
    }
    for (const bool gone : {false, true}) {  // a guest who comes to that quest itself an hour later: it is theirs to play
        StoryQuest q;
        q.play_stage(50);
        q.pass(1000);
        if (gone) q.drop();
        q.pass(3600'000);
        q.linked = true;
        q.start(q.guest, 50);
        q.pass(60'000);
        CHECK(q.asked == 0 && q.guest.guest.queue.empty());
        q.start(q.host, 60);  // and what the host does now is still shared
        q.start(q.guest, 60);
        q.play(q.host);
        q.pass(3000);
        CHECK(q.asked == 1 && q.guest.state == 1);
    }
    {   // A talk of the host's (a shop, a choice), and the guest begins the same one: while the host is still in it, it is
        // one talk for both; but nothing is chosen for them once the host is done with it, unless they were on their way
        // there after the host: by a save, or because it broke off or began anew without a word.
        enum { Own, Still, FromSave, BrokeOff, Anew };
        for (const int how : {Own, Still, FromSave, BrokeOff, Anew}) {
            StoryQuest q;
            q.goes_on = false;
            q.start(q.host, 50);
            if (how == BrokeOff || how == Anew) q.start(q.guest, 50), q.blocked = "loading";
            q.play(q.host);
            if (how == BrokeOff) q.pass(1000), q.own(q.guest, story_msg(story::What::Ended, q.guest.id, 0, 1));
            if (how != Still) q.play(q.host), q.play(q.host);
            q.pass(5000);
            CHECK(q.asked == 0);
            q.blocked = nullptr;
            q.start(q.guest, 50, 0, how == FromSave);
            q.pass(60'000);
            CHECK(q.asked == (how == Own ? 0u : how == Still ? 1u : StoryQuest::kSteps));
            if (how != Own) continue;
            while (q.guest.id) q.play(q.guest);  // they choose themselves; and what comes after it is shared again
            q.start(q.host, 51);
            q.start(q.guest, 51);
            q.play(q.host);
            q.pass(3000);
            CHECK(q.asked == 1 && q.guest.state == 1);
        }
    }
    for (const bool loads : {false, true}) {
        // The guest is through a quest that the host is still in, and begins it again: the host's steps are of the round
        // they are through. Not so if a save from before it was loaded.
        StoryQuest q;
        q.goes_on = false;
        q.start(q.guest, 50);
        q.start(q.host, 50);
        q.play(q.host);
        q.pass(3000);
        while (q.guest.id) q.play(q.guest);
        q.pass(60'000);
        CHECK(q.asked == 1);
        if (loads) q.start(q.guest, 40, 0, true);
        q.pass(600'000);
        q.start(q.guest, 50);
        q.pass(60'000);
        CHECK(q.asked == (loads ? 2u : 1u) && q.guest.key == 50 && q.guest.state == (loads ? 1u : 0u));
    }
    {   // One the guest had finished before, and begins again long after the host's round of it, far from them.
        StoryQuest q;
        q.goes_on = false;
        q.start(q.guest, 50);
        for (uint32_t i = 0; i < StoryQuest::kSteps; ++i) q.play(q.guest);
        q.blocked = story::kTooFar;
        q.play_stage(50);
        q.pass(story::Host::kAgainMs);
        auto soon = q;
        q.pass(3600'000);
        for (StoryQuest* each : {&q, &soon}) {
            each->start(each->guest, 50);
            each->blocked = nullptr;
            each->pass(60'000);
            CHECK(each->asked == 0);
        }
    }
    {   // Both did it, and the guest's begins once more, a moment before the host's: the last round is not played
        // again there, the new one is.
        StoryQuest q;
        q.goes_on = false;
        q.start(q.guest, 50);
        q.play_stage(50);
        q.pass(60'000);
        CHECK(q.asked == StoryQuest::kSteps && !q.guest.id);
        q.start(q.guest, 50);
        q.pass(60'000);
        CHECK(q.asked == StoryQuest::kSteps && q.guest.state == 0);
        q.start(q.host, 50);
        q.play(q.host);
        q.pass(3000);
        CHECK(q.guest.state == 1);
        // It failed there and begins again, while the host comes to the end: all of it, or the guest stays behind.
        q.own(q.guest, story_msg(story::What::Ended, q.guest.id, 0, 1));
        q.play(q.host);
        q.play(q.host);
        q.pass(5000);
        q.start(q.guest, 50);
        q.pass(60'000);
        CHECK(!q.guest.id && q.guest.key == 51);
        // The host's next round is ahead of the guest's: its steps wait for it.
        q.start(q.host, 50);
        q.play(q.host);
        q.pass(60'000);
        CHECK(!q.guest.id);
        q.start(q.guest, 50);
        q.pass(3000);
        CHECK(q.guest.state == 1);
    }
    {   // The guest goes ahead of the host and begins once more: the rest of the host's round is behind them, not ahead.
        StoryQuest q;
        q.goes_on = false;
        q.start(q.host, 50), q.start(q.guest, 50);
        q.play(q.host);
        for (int i = 0; i < 3; ++i) q.play(q.guest);
        q.pass(3000);
        q.start(q.guest, 50);
        for (int i = 0; i < 2; ++i) q.play(q.guest);
        q.play(q.host), q.pass(5000), q.play(q.host);
        q.pass(60'000);
        CHECK(q.asked == 0 && q.guest.state == 2);
    }
    {   // The same when the guest's first round took a shorter way, and the host's steps had to wait.
        StoryQuest q;
        q.goes_on = false;
        q.start(q.host, 50), q.start(q.guest, 50);
        q.own(q.guest, story_msg(story::What::AskBranch, q.guest.id, 1));
        q.own(q.guest, story_msg(story::What::Taken, q.guest.id, 1));
        q.own(q.guest, story_msg(story::What::Ended, q.guest.id));
        q.blocked = "loading";
        q.play(q.host), q.pass(3000), q.play(q.host), q.pass(3000);
        q.start(q.guest, 50);
        q.blocked = nullptr;
        q.play(q.guest);
        q.pass(60'000);
        CHECK(q.asked == 0 && q.guest.state == 1);
    }
    for (const bool from_save : {false, true}) {
        // One the host finished long ago, before the link was gone for long, is not played into the guest's now.
        StoryQuest q;
        q.play_stage(50);
        q.pass(3000);
        CHECK(q.guest.guest.queue.size() == StoryQuest::kSteps);
        q.drop();
        q.pass(story::Host::kEndedMs + 1000);
        q.start(q.guest, 50, 0, from_save);
        q.linked = true;
        q.start(q.host, 60);
        q.play(q.host);
        q.pass(60'000);
        CHECK(q.asked == 0 && q.guest.state == 0);
    }
    {   // The guest's next stage begins a moment before the one is over that a step of the host's ends: it is on the way
        // after them all the same.
        StoryQuest q;
        q.early = true;
        q.start(q.guest, 50);
        for (int i = 0; i < 2; ++i) q.play(q.guest);
        q.play_stage(50);
        q.start(q.host, 51);
        while (q.host.id) q.play(q.host);
        q.pass(60'000);
        CHECK(q.asked == 1 + StoryQuest::kSteps && q.guest.steps() == q.host.steps());
    }
    for (const bool drops : {false, true}) {  // away for long while the host goes on: nothing of it is lost
        StoryQuest q;
        q.start(q.guest, 50);
        q.blocked = story::kTooFar;
        q.play_stage(50);
        q.play_stage(51);
        q.start(q.host, 52);
        q.play(q.host);
        q.play(q.host);
        q.pass(story::Host::kEndedMs + 300'000);
        if (drops) q.drop(), q.pass(30'000), q.linked = true;
        q.blocked = nullptr;
        q.pass(60'000);
        CHECK(q.asked == 8 && q.guest.steps() == q.host.steps() && !q.said(NoteWhat::Elsewhere));
    }
    for (const bool ended : {false, true}) {
        // Another friend hosts next, or the same one's game crashed: what waited is not for this story, and not a word
        // is said of it. The first one, with that game back again, has theirs done as soon as they are heard.
        StoryQuest q;
        q.start(q.guest, 50);
        q.start(q.host, 50);
        q.blocked = "loading";
        do q.play(q.host);
        while (ended && q.host.id);
        q.pass(3000);
        auto back = q;
        q.restart(q.host, 60, 0);
        back.drop();
        for (StoryQuest* each : {&q, &back}) {
            each->guest.guest.notes.clear();
            each->linked = true, each->blocked = story::kTooFar, each->pass(60'000);
            CHECK(each->said(NoteWhat::Waits) == (each == &back));
            each->blocked = nullptr, each->pass(60'000);
        }
        CHECK(q.asked == 0 && q.guest.guest.notes.empty() && back.asked == (ended ? StoryQuest::kSteps : 1u));
        q.play(q.host);
        q.pass(30'000);
        CHECK(q.asked == 0 && q.guest.guest.queue.size() == 1 && q.guest.guest.queue.front().step.key == 60);
    }
    {   // The same for an event, which goes in at once when it fits.
        StoryGame g(kStoryB);
        auto step = story_step(1, story::Kind::Event, 0, 2);
        step.over = true;
        g.guest.on_step(step);
        g.guest.stop();
        CHECK(g.loop().empty() && g.guest.queue.size() == 1);
        g.guest.on_step(step);
        CHECK(g.loop().size() == 1);
    }
    {   // The end of a stage came just before the link went, for longer than the host sends it: its other steps count
        // as over too, and wait as well.
        StoryQuest q;
        q.start(q.guest, 50);
        q.start(q.host, 50);
        q.blocked = "loading";
        for (uint32_t i = 0; i < StoryQuest::kSteps; ++i) q.play(q.host), q.pass(300);
        q.drop();
        q.pass(story::Host::kEndedMs + 60'000);
        q.linked = true, q.blocked = nullptr;
        q.start(q.host, 51);
        q.play(q.host);
        q.pass(60'000);
        CHECK(q.guest.steps() == q.host.steps());
    }
    {   // The host goes a way and back again while the link is gone: a guest who waits there does not set out on it.
        StoryGame host(kStoryA), guest(kStoryB);
        const auto talk = [&](const char* blocked) {
            for (int i = 0; i < 300; ++i) {
                host.now += 100, guest.now += 100;
                host.host.on = true;
                host.host.tick(host.stages, host.now);
                for (const auto& s : host.sent()) guest.guest.on_step(s);
                for (const auto& m : guest.loop(blocked)) guest.branch(m.number);
            }
        };
        host.do_branch(0);
        talk("loading");
        host.host.stop(), guest.guest.stop();
        host.do_branch(7);
        CHECK(host.state == 0);
        talk(nullptr);
        host.do_branch(2);
        talk(nullptr);
        CHECK(host.state == 3 && guest.state == 3);
    }
    {   // One the guest does over and over: the host's only round of it is not played into any later one of theirs.
        StoryQuest q;
        q.goes_on = false;
        q.start(q.host, 60);
        q.play(q.host);
        q.pass(1000);
        for (int round = 0; round < 4; ++round) {
            q.start(q.guest, 50);
            if (!round) q.play_stage(50);
            q.pass(30'000);
            CHECK(q.asked == StoryQuest::kSteps && !q.guest.id == !round);
            while (q.guest.id) q.play(q.guest);
        }
    }
    {   // A long scene in a step of theirs: what comes after it waits, and that is not "another point of the story".
        StoryGame g(kStoryB);
        auto step = story_step(1, story::Kind::Branch, 0, 2);
        step.b = step.ended = true, step.took_ms = 60'000;
        auto next = story_step(2, story::Kind::Branch, 0, 0);
        next.key = 77;
        g.guest.on_step(step);
        g.guest.on_step(next);
        CHECK(g.loop().size() == 1);
        g.own(story_msg(story::What::Taken, kStoryB, 2));
        for (int i = 0; i < 100; ++i) g.now += 500, g.loop();
        CHECK(!g.said(NoteWhat::Elsewhere));
        g.own(story_moved(kStoryB, 6, 2));
        g.now += 500;
        g.loop();
        CHECK(!g.said(NoteWhat::Elsewhere) && g.said(NoteWhat::Done));
    }
    {   // Nor while a step of theirs is only left to our own client for a while: as long as the host's took to leave that
        // state, but not much longer than half a minute; and not just when ours may do so too.
        for (const uint32_t stayed : {25'000u, 33'000u, 600'000u}) {
            StoryGame g(kStoryB);
            g.settled = false;
            auto step = story_step(1, story::Kind::Branch, 0, 2);
            step.stayed_ms = stayed;
            auto next = story_step(2, story::Kind::Branch, 0, 0);
            next.key = 77;
            g.guest.on_step(step);
            g.guest.on_step(next);
            const uint32_t start = g.now;
            const uint32_t due = stayed == 600'000 ? story::Guest::kLongStayMs : stayed + story::Guest::kOursFirstMs;
            while (g.now - start < 60'000 && g.loop().empty()) g.now += 100;
            CHECK(g.now - start == due && !g.said(NoteWhat::Elsewhere));
        }
    }
    // Whatever goes when: in the end the guest is where the host is, and at no time ahead of them.
    for (uint32_t seed = 1; seed <= 200; ++seed) {
        StoryRng rng(seed);
        const bool host_restarts = seed % 4 == 0;
        StoryQuest q;
        q.lag_ms = rng() % 1500;
        q.start(q.host, 50);
        q.start(q.guest, 50);
        uint32_t furthest = q.host.steps(), saved_at = q.guest.steps(), host_saved_at = furthest;
        for (int round = 0; round < 300; ++round) {
            if (q.host.key < 56 && rng() % 6 == 0) {
                if (q.host.id) q.play(q.host);
                else q.start(q.host, q.host.key);
            }
            furthest = std::max(furthest, q.host.steps());
            if (rng() % 10 == 0) saved_at = q.guest.steps(), host_saved_at = q.host.steps();
            if (q.linked ? rng() % 25 == 0 : rng() % 5 == 0) q.linked ? q.drop() : void(q.linked = true);
            if (rng() % 50 == 0) q.restart(q.guest, saved_at / StoryQuest::kSteps, saved_at % StoryQuest::kSteps);
            if (host_restarts && rng() % 60 == 0) {
                q.restart(q.host, host_saved_at / StoryQuest::kSteps, host_saved_at % StoryQuest::kSteps);
            }
            if (rng() % 10 == 0) q.blocked = q.blocked ? nullptr : "loading";
            q.pass(100 * (1 + rng() % 20));
            CHECK(q.guest.steps() <= furthest);
        }
        q.linked = true, q.blocked = nullptr;
        q.pass(600'000);
        CHECK(q.guest.steps() <= furthest);
        // What a host did before their game began again is only known to that one: the guest may stay behind.
        if (!host_restarts) CHECK(q.guest.steps() == q.host.steps() && q.asked > 0);
        q.pass(story::Host::kEndedMs + story::Guest::kUnheardMs);
        CHECK(host_restarts || q.guest.guest.queue.empty());
    }
}

// Where the other player is, as far as we know it.
void test_story_apart() {
    using story::why_apart;
    constexpr float near_m = story::kNearM, far_m = story::kNearM + 1;
    CHECK(!why_apart(near_m, std::nullopt) && !why_apart(near_m, far_m));  // riding: the copy stays behind
    CHECK(why_apart(far_m, std::nullopt) == story::kTooFar && why_apart(far_m, 0.0f) == story::kTooFar);
    CHECK(!why_apart(std::nullopt, near_m));  // they load, and were beside us when they took the step
    CHECK(why_apart(std::nullopt, far_m) == story::kNoPlace && why_apart(std::nullopt, std::nullopt) == story::kNoPlace);
    CHECK(why_apart(std::numeric_limits<float>::quiet_NaN(), std::nullopt));
}

// Two whole games over a bad line: the guest only ever asks what the host did in the very state the guest is in,
// and with a good line and a guest that just follows, both end up at the same place, also when the two only
// start to share halfway.
void test_story_together() {
    using story::Kind;
    using story::What;
    for (uint32_t seed = 1; seed <= 60; ++seed) {
        StoryRng rng(seed);
        const bool bad_line = seed % 2 == 0, own_play = seed % 3 == 0, late = seed % 4 == 1, breaks = seed % 5 == 0;
        StoryGame host(kStoryA), guest(kStoryB);
        guest.settled = guest.gets_in = false;
        std::optional<uint32_t> waiting;  // a branch of the guest's stage that its server holds until it is told to go on
        std::set<std::tuple<Kind, uint32_t, uint32_t>> did;  // by the host: kind, state, number
        std::vector<std::vector<uint8_t>> line;
        size_t asked = 0;
        for (int round = 0; round < 3000; ++round) {
            host.now += 200, guest.now += 200;
            if (round < 300 && rng() % 3 == 0) {
                const uint32_t n = rng() % 3, state = host.state;
                const bool branch = rng() % 2;
                did.insert({branch ? Kind::Branch : Kind::Event, state, n});
                if (branch && n == 2) {  // one with a cutscene: the server waits for the client
                    host.own({.what = What::AskBranch, .id = kStoryA, .number = n, .a = 1});
                    host.branch(n);
                } else {
                    branch ? host.do_branch(n) : host.do_event(n);
                }
            }
            if (bad_line && rng() % 40 == 0) host.host = {};  // the host's game began again
            if (breaks && round % 100 == 99) host.host.stop(), guest.guest.stop(), line.clear();  // the link is lost
            host.host.on = !late || round >= 150;
            host.host.tick(host.stages, host.now);
            if (own_play && !waiting && rng() % 10 == 0) guest.do_branch(rng() % 3);
            while (auto b = host.host.on ? host.host.take() : std::nullopt) {
                if (bad_line && rng() % 5 == 0) continue;                              // lost
                line.push_back(*b);
                if (bad_line && rng() % 5 == 0) line.push_back(*b);                    // twice
                if (bad_line && rng() % 5 == 0) std::shuffle(line.begin(), line.end(), rng);  // out of order
                if (bad_line && rng() % 5 == 0) line.push_back(std::vector<uint8_t>(rng() % 40, uint8_t(rng())));
            }
            for (size_t n = rng() % 4; n > 0 && !line.empty(); --n) {
                if (const auto s = story::decode(line.front())) guest.guest.on_step(*s);
                line.erase(line.begin());
            }
            const bool blocked = round / 40 % 5 == 4;
            for (const auto& m : guest.loop(blocked ? "loading" : nullptr)) {
                if (rng() % 20 == 0) continue;  // no packet of the client's to go in with
                guest.guest.went_in(m, guest.stages, guest.now);
                if (m.what == What::AskEnd) {
                    if (!waiting) guest.own(story_msg(What::NoWait, kStoryB));
                    if (waiting) guest.own(story_moved(kStoryB, guest.state = StoryGame::leads_to(guest.state, *waiting), *waiting));
                    if (waiting) guest.on.clear();
                    waiting.reset();
                    continue;
                }
                ++asked;
                CHECK(!blocked && !waiting && m.id == kStoryB);
                const Kind kind = m.what == What::AskBranch ? Kind::Branch : Kind::Event;
                CHECK(did.contains({kind, guest.state, m.number}));
                if (kind == Kind::Event) CHECK(m.state == guest.state);
                if (rng() % 8 == 0 && bad_line) {  // our server says no, or nothing
                    if (kind == Kind::Branch && rng() % 2) guest.own({.what = What::Refused, .id = kStoryB});
                } else if (m.a && kind == Kind::Branch) {
                    waiting = m.number;
                    guest.own(story_msg(What::Taken, kStoryB, m.number));
                } else {
                    kind == Kind::Branch ? guest.branch(m.number) : guest.event(m.number);
                }
            }
            CHECK(guest.guest.queue.size() <= story::Guest::kMaxQueue && guest.guest.asked.size() < 200);
        }
        CHECK(asked > 0 && !waiting);  // whatever happens, the guest's quest never stays put
        if (!bad_line && !own_play && !breaks) {  // (a way round and back that got lost with the link is not sent again)
            CHECK(guest.state == host.state && guest.on == host.on);
            CHECK(guest.guest.queue.empty() && guest.guest.asked.empty());
            CHECK(late || guest.guest.known.size() == host.host.seq);  // one who joins late is not taken round in circles
        }
    }
}

// Two whole games on one quest stage, whose own clients play too, and where a request takes its time: until a packet of
// the client's comes by to go in with, until it is answered, until we see that. A server takes a branch for the state it
// is in, whichever was meant.
struct StoryLive {
    struct State {
        std::vector<uint32_t> to;  // where each way leads
        uint32_t lasts_ms = 0;     // after so long the client takes the first one by itself; 0: only a player goes on
    };
    struct Place {
        uint32_t state = 0, moves = 0;  // moves: how far in the quest, also when it goes round; out of that: kOut and on
    };
    static constexpr uint32_t kOut = 1000;
    struct Request {
        uint32_t at = 0, number = 0, meant = 0;
        bool ours = false;
    };
    struct Seen {
        uint32_t at = 0;
        story::Msg m;
        bool ours = false;  // one of the mod's requests goes by
    };
    struct Game {
        story::Stages stages;
        story::Host host;
        story::Guest guest;
        uint64_t id = 0;
        Place place;                                   // the server's
        uint32_t client = 0, since = 0, lasts_ms = 0;  // the client's: its state, since then, and how long it lasts
        bool asked = false;                            // the client waits for an answer
        uint32_t packet_ms = 0;                        // its next packet of any kind
        uint32_t branch_ms = 0;                        // its last one that asks for a branch
        std::deque<std::pair<uint32_t, story::Msg>> waiting;  // ours, for that packet
        std::deque<Request> requests;
        std::deque<Seen> seen;
        std::deque<std::pair<uint32_t, uint32_t>> answers;  // when the client hears that it is in a new state
    };
    std::vector<State> chart;
    Game host, guest;
    StoryRng rng;
    uint32_t now = 1000, ids = 0x1000, packets_ms = 100, jitter_ms = 10, lag_ms = 40;
    bool linked = true;
    const char* blocked = nullptr;
    uint32_t furthest = 0, furthest_round = 0;  // the host's quest, ever; and as long as it went round
    // Requests taken in another state than they were meant for; moves by the mod, and those further than the host was.
    int skipped = 0, by_mod = 0, beyond = 0;
    std::deque<std::pair<uint32_t, std::vector<uint8_t>>> line;

    StoryLive(std::vector<State> c, uint32_t seed) : chart(std::move(c)), rng(seed) { load(host, {}), load(guest, {}); }

    void own(Game& g, const story::Msg& m, bool from_save = false) {
        g.host.on_own(m, g.stages, now);
        g.guest.on_own(m, g.stages, now, from_save);
        g.stages.apply(m, now);
        if (!linked) g.host.tick(g.stages, now);
    }
    void enter(Game& g, uint32_t state) {
        g.client = state, g.since = now, g.asked = false;
        g.lasts_ms = chart[state].lasts_ms ? chart[state].lasts_ms + rng() % (jitter_ms + 1) : 0;
    }
    // The quest fails and goes on from an earlier state.
    void fail(Game& g, uint32_t to) {
        own(g, story_msg(story::What::Failed, g.id, 9));
        own(g, story_moved(g.id, to, 9));
        g.place = {to, to};
        enter(g, to);
    }
    // A save is loaded; `crashed`: in a new run of the game.
    void load(Game& g, Place p, bool crashed = true) {
        if (crashed && g.id) drop();
        if (crashed) g.stages = {}, g.host = {}, g.guest = {};
        g.waiting.clear(), g.requests.clear(), g.seen.clear(), g.answers.clear();
        g.id = ++ids, g.place = p;
        own(g, story_start(g.id), true);
        own(g, story_moved(g.id, p.state), true);
        enter(g, p.state);
    }
    void drop() { linked = host.host.on = false, line.clear(), host.host.stop(), guest.guest.stop(); }

    // Any packet of the client's: ours go in right before it, but not next to one that asks for a branch (troc_sniffer).
    void packet(Game& g) {
        for (; !g.waiting.empty(); g.waiting.pop_front()) {
            const auto& [at, m] = g.waiting.front();
            if (now - at > 3000 || now - g.branch_ms < 1000) continue;
            uint32_t meant = UINT32_MAX;  // the stage went on already
            for (const auto& a : g.guest.asked) meant = a.is(m) ? a.step.state : meant;
            g.seen.push_back({now + 10, m, true});
            g.requests.push_back({now + 10, m.number, meant, true});
        }
        g.packet_ms = now + packets_ms / 2 + rng() % packets_ms;
    }
    // Our client or our player goes on.
    void go(Game& g, uint32_t way = 0) {
        if (g.asked || way >= chart[g.client].to.size()) return;
        g.asked = true, g.branch_ms = now;
        g.seen.push_back({now + 10, story_msg(story::What::AskBranch, g.id, way)});
        packet(g);
        g.requests.push_back({now + 10, way, g.client});
    }
    void serve(Game& g, const Request& r) {
        const auto& to = chart[g.place.state].to;
        if (r.number >= to.size()) {
            g.seen.push_back({now + 10, story_msg(story::What::Refused, g.id)});
            return void(g.answers.emplace_back(now + 20, g.place.state));
        }
        skipped += r.meant != g.place.state;
        const uint32_t moves = r.number == 1 ? kOut : g.place.moves + 1;  // the second way leads out of the round
        if (r.ours) ++by_mod, beyond += moves > (moves < kOut ? furthest_round : furthest);
        g.place = {to[r.number], moves};
        g.seen.push_back({now + 10, story_msg(story::What::Taken, g.id, r.number)});
        g.seen.push_back({now + 10, story_moved(g.id, g.place.state, r.number)});
        g.answers.emplace_back(now + 20, g.place.state);
    }
    void run(uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 10) {
            now += 10;
            for (Game* g : {&host, &guest}) {
                for (; !g->requests.empty() && g->requests.front().at <= now; g->requests.pop_front()) {
                    serve(*g, g->requests.front());
                }
                for (; !g->seen.empty() && g->seen.front().at <= now; g->seen.pop_front()) {
                    const Seen& s = g->seen.front();
                    s.ours ? g->guest.went_in(s.m, g->stages, now) : own(*g, s.m);
                }
                for (; !g->answers.empty() && g->answers.front().first <= now; g->answers.pop_front()) {
                    enter(*g, g->answers.front().second);
                }
                if (g->lasts_ms && now - g->since >= g->lasts_ms) go(*g);
                if (now >= g->packet_ms) packet(*g);
            }
            furthest = std::max(furthest, host.place.moves);
            if (host.place.moves < kOut) furthest_round = std::max(furthest_round, host.place.moves);
            if (!linked || now % 100) continue;
            host.host.on = true;
            host.host.tick(host.stages, now);
            while (auto b = host.host.take()) line.emplace_back(now + lag_ms, std::move(*b));
            for (; !line.empty() && line.front().first <= now; line.pop_front()) {
                if (const auto s = story::decode(line.front().second)) guest.guest.on_step(*s);
            }
            guest.guest.tick(guest.stages, blocked, now);
            while (const auto m = guest.guest.next(guest.stages, blocked, now)) {
                if (m->what == story::What::AskBranch) guest.waiting.emplace_back(now, *m);
            }
        }
    }
};

// The guest's own client comes first, or the host's step would count for the state after it.
void test_story_live() {
    using State = StoryLive::State;
    for (uint32_t seed = 1; seed <= 90; ++seed) {
        // The host's player does one step, and the states after it go on by themselves in both games.
        StoryRng rng(seed);
        std::vector<State> chart = {{{1}}};
        for (uint32_t i = 1; i < 7; ++i) chart.push_back({{i + 1}, 2500 + rng() % 5000 + (seed % 3 ? 0 : 30000)});
        chart.push_back({});
        StoryLive q(chart, seed);
        q.packets_ms = std::array{30u, 100u, 250u}[seed / 2 % 3], q.jitter_ms = seed % 2 ? 10 : 500;
        q.run(5000);
        q.go(q.host);
        q.run(300'000);
        CHECK(q.host.place.moves == 7 && q.guest.place.moves == 7 && q.skipped == 0 && q.by_mod == 1);
    }
    for (const uint32_t states : {2u, 3u, 5u}) {
        // A quest that goes round, by itself or by both players' hands, the guest a little before or after the host.
        for (const int first : {-3000, -200, 200, 1500, 3000, 9000}) {
            for (const bool by_hand : {false, true}) {
                StoryRng rng(states * 100 + first);
                std::vector<State> chart;
                for (uint32_t i = 0; i < states; ++i) {
                    chart.push_back({{(i + 1) % states}, by_hand ? 0 : 4000 + rng() % 4000});
                }
                StoryLive q(chart, 7);
                (first > 0 ? q.host : q.guest).since += std::abs(first);
                if (!by_hand) (first > 0 ? q.host : q.guest).lasts_ms += std::abs(first);
                for (uint32_t t = 0; t < 120'000; t += 100) {
                    if (by_hand && t % 6000 == 3000) q.go(first > 0 ? q.guest : q.host);
                    if (by_hand && t % 6000 == (3000u + std::abs(first)) % 6000) q.go(first > 0 ? q.host : q.guest);
                    q.run(100);
                }
                CHECK(q.skipped == 0 && q.beyond == 0);
            }
        }
    }
    for (const bool ahead : {false, true}) {
        // Two states, round and round. A guest who loads a save goes on from there: what they did since has not happened,
        // what they did before has, and is not done for them again.
        StoryLive q({{{1}}, {{0}}}, 1);
        q.go(q.guest), q.run(3000);
        if (ahead) q.go(q.guest), q.run(3000);
        q.load(q.guest, ahead ? q.guest.place : StoryLive::Place{}, false);
        q.run(3000);
        q.go(q.host), q.run(60'000);
        CHECK(q.by_mod == !ahead && q.guest.place.moves == (ahead ? 2u : 1u));
    }
    for (const bool on : {false, true}) {
        // The same after a step of the host's that the guest followed: it comes again after the save, and is not done
        // once more, at the same place or when the guest's own way leads there again.
        StoryLive q({{{1}}, {{2}}, {{0}}}, 1);
        q.go(q.host), q.run(5000);
        CHECK(q.by_mod == 1 && q.guest.place.moves == 1);
        if (on) q.go(q.guest), q.run(3000), q.go(q.guest), q.run(3000);
        q.load(q.guest, q.guest.place, false);
        q.run(30'000);
        CHECK(q.by_mod == 1 && q.guest.guest.queue.empty());
        if (!on) q.go(q.guest), q.run(3000), q.go(q.guest), q.run(3000);
        q.run(30'000);
        CHECK(q.by_mod == 1 && q.guest.place.moves == 3);
    }
    {   // A save from before all that this game has seen of the quest: the host's steps lead from there to them too.
        StoryLive q({{{1}}, {{2}}, {{3}}, {{4}}, {}}, 1);
        for (int i = 0; i < 2; ++i) q.go(q.host), q.run(5000);
        q.load(q.guest, {2, 2}), q.linked = true;
        q.go(q.host), q.run(20'000);
        CHECK(q.guest.place.moves == 3);
        q.load(q.guest, {1, 1}, false);
        q.run(60'000);
        CHECK(q.guest.place.moves == 3);
    }
    {   // Out of a state another way than the host while they are apart, and back there: the host's is behind them.
        StoryLive q({{{1, 2}}, {}, {{0}}}, 1);
        q.blocked = story::kTooFar;
        q.go(q.host), q.run(3000);
        q.go(q.guest, 1), q.run(3000), q.go(q.guest), q.run(3000);
        q.blocked = nullptr;
        q.run(60'000);
        CHECK(q.by_mod == 0 && q.guest.place.state == 0);
    }
    {   // The guest fails, and does again what they had done alone: the host's step from there on is still ahead.
        StoryLive q({{{1}}, {{2}}, {{3}}, {}}, 1);
        for (int i = 0; i < 2; ++i) q.go(q.host), q.run(5000);
        q.go(q.guest), q.run(3000);
        q.fail(q.guest, 1);
        q.go(q.guest), q.run(3000);
        q.go(q.host), q.run(60'000);
        CHECK(q.guest.place.state == 3 && q.by_mod == 3);
    }
    {   // The host fails and does a step again that the guest is past, in a quest that goes round.
        StoryLive q({{{1}}, {{0}}}, 1);
        q.go(q.host), q.run(5000);
        q.go(q.guest), q.run(3000);
        q.fail(q.host, 0);
        q.run(3000);
        q.go(q.host), q.run(60'000);
        CHECK(q.guest.place.state == 0 && q.by_mod == 1);
    }
    {   // Our own client was first, so the mod's request was left behind; and round again, that is not made up for.
        StoryLive q({{{1}}, {{0}}}, 1);
        q.go(q.host);
        while (q.guest.guest.asked.empty()) q.run(10);
        for (int i = 0; i < 2; ++i) q.guest.waiting.clear(), q.go(q.guest), q.run(200);
        q.run(60'000);
        CHECK(q.by_mod == 0 && q.guest.place.moves == 2 && q.guest.guest.queue.empty());
    }
    // A quest that goes round until a player finds the way out, some of its states going on by themselves. Links are
    // lost, either player loads a save or has to start the game again, and the guest may play as well, only not both of the
    // last two: a new game does not know how often it went round. What is left is a request that comes to our server
    // just as the state it was meant for ends.
    int by_mod = 0, beyond = 0, skipped = 0;
    for (uint32_t seed = 1; seed <= 400; ++seed) {
        StoryRng rng(seed);
        const bool link = rng() % 2, host_loads = rng() % 2, guest_loads = rng() % 2, guest_plays = rng() % 2;
        const uint32_t ring = 2 + rng() % 4, tail = 1 + rng() % 4;
        const auto lasts = [&] { return rng() % 2 ? 2000 + rng() % 6000 : 0u; };
        std::vector<State> chart = {{{1, ring}}};
        for (uint32_t i = 1; i < ring; ++i) chart.push_back({{(i + 1) % ring}, lasts()});
        for (uint32_t i = 0; i < tail; ++i) chart.push_back({{ring + i + 1}, lasts()});
        chart.push_back({});
        StoryLive q(chart, seed);
        q.jitter_ms = 500, q.lag_ms = 20 + rng() % 300, q.packets_ms = 30 + rng() % 200;
        StoryLive::Place host_save, guest_save;
        for (int i = 0; i < 1200; ++i) {
            if (rng() % 25 == 0) q.go(q.host, q.host.client == 0 && rng() % 5 == 0);
            if (guest_plays && rng() % 25 == 0) q.go(q.guest, q.guest.client == 0 && rng() % 12 == 0);
            if (q.linked ? link && rng() % 150 == 0 : rng() % 40 == 0) q.linked ? q.drop() : void(q.linked = true);
            if (link && rng() % 60 == 0) q.blocked = q.blocked ? nullptr : "loading";
            if (rng() % 100 == 0) host_save = q.host.place;
            if (rng() % 100 == 0) guest_save = q.guest.place;
            if (host_loads && rng() % 250 == 0) q.load(q.host, host_save, rng() % 2);
            if (guest_loads && rng() % 250 == 0) q.load(q.guest, guest_save, !guest_plays && rng() % 2);
            q.run(200);
        }
        by_mod += q.by_mod, beyond += q.beyond, skipped += q.skipped;
        if (link || host_loads || guest_loads || guest_plays) continue;
        q.run(300'000);
        CHECK(q.guest.client == q.host.client);  // nothing went wrong: they are together
    }
    CHECK(by_mod > 1000 && beyond == 0 && skipped * 500 <= by_mod);
}

void test_story() {
    test_story_layouts();
    test_story_wire();
    test_story_stages();
    test_story_host();
    test_story_guest();
    test_story_waits_for_the_client();
    test_story_ends();
    test_story_apart();
    test_story_together();
    test_story_live();
}

// Trace quests (common/journal.h): only entries new or changed since the last message are told.
void test_journal() {
    const journal::List& quests = journal::kLists[1];  // head 7, entries of 34
    std::vector<uint8_t> msg(quests.head + 3 * quests.entry, 0);
    msg[0] = 4;
    for (uint32_t i = 0; i < 3; ++i) msg[quests.head + i * quests.entry] = static_cast<uint8_t>(0xA0 + i);
    msg[quests.head + 4] = 2;  // the first one's state
    journal::Seen seen;
    const auto first = seen.changed(quests, msg, 2);
    CHECK(first && first->size() == 2 && (*first)[0] == " A0:02 A1:" && (*first)[1] == " A2:");
    CHECK(seen.changed(quests, msg)->empty());
    msg[quests.head + quests.entry + 5] = 1;
    const auto next = seen.changed(quests, msg);
    CHECK(next && next->size() == 1 && (*next)[0] == " A1:0001");
    seen.clear();
    CHECK(seen.changed(quests, msg)->size() == 1);
    CHECK(!seen.changed(quests, std::span(msg).first(msg.size() - 1)));  // cut short
    CHECK(!seen.changed(quests, std::span(msg).first(6)) && !seen.changed(quests, {}));
    msg[0] = 0;
    CHECK(!seen.changed(quests, msg));  // neither whole nor a part
}
