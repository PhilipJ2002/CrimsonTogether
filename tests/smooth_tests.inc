// What the other player's steps and the guarded reads must keep doing (remote_puppet.h, safe_memory.cpp).
// Included from tests.cpp inside its anonymous namespace.

void test_step_thinner() {
    // Two frame times by turns: how many of 2 s of steps are left out, and the most that go in within any 400 ms.
    const auto play = [](uint64_t one_us, uint64_t other_us) {
        cdmp::net::StepThinner t;
        std::vector<uint64_t> in;
        int left_out = 0;
        size_t most = 0;
        for (uint64_t us = 0, i = 0; us < 2000000; us += i++ % 2 ? one_us : other_us) {
            const uint64_t ts = 5000 + us / 1000;
            if (!t.take(ts, 0xFFFFFFFFu)) { ++left_out; continue; }
            in.push_back(ts);
            most = std::max<size_t>(most, std::count_if(in.begin(), in.end(), [&](uint64_t x) { return x + 400 > ts; }));
        }
        return std::pair{left_out, most};
    };
    CHECK(play(16667, 16667).first == 0);  // up to 60 fps: all of them, however uneven
    CHECK(play(28571, 28571).first == 0);
    CHECK(play(13000, 20400).first == 0);
    CHECK(play(10000, 25000).first == 0);
    CHECK(play(15000, 33000).first == 0);
    for (uint64_t fps : {63, 75, 90, 120, 144, 165, 240, 360, 1000}) {
        const uint64_t us = 1000000 / fps;
        CHECK(play(us, us).second >= 24);
        for (uint64_t apart : {0, 5, 9}) {  // the client's 30 have room for them and for some actions
            CHECK(play(us - us * apart / 10, us + us * apart / 10).second <= 26);
        }
    }
    cdmp::net::StepThinner t;
    CHECK(t.take(1000, 0xFFFFFFFFu));
    CHECK(!t.take(1000, 0xFFFFFFFFu));
    CHECK(!t.take(1003, 0xFFFFFFFFu));
    for (uint32_t i = 0; i < 50; ++i) CHECK(t.take(1003 + i, i % 2 ? 0xFFFFFFFFu : 0xB0100002u));  // on and off: always
    CHECK(t.take(1057, 0xFFFFFFFFu));  // and that costs none of the steps after it
    CHECK(t.take(3000, 0xFFFFFFFFu));  // the first after a gap
    CHECK(!t.take(3001, 0xFFFFFFFFu));
    CHECK(t.take(10, 0xFFFFFFFFu));  // their game started again: its clock is behind
    CHECK(!t.take(11, 0xFFFFFFFFu));
}

void test_safe_read_memory_given_back() {
    using cdmp::game::safe_read;
    constexpr size_t kPage = 0x1000;
    auto* const mem = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4 * kPage, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    CHECK(mem != nullptr);
    if (!mem) return;
    const auto at = reinterpret_cast<uintptr_t>(mem);
    std::memset(mem, 0x5A, 4 * kPage);
    uint8_t got[16];
    CHECK(safe_read(at + 3 * kPage, got, sizeof got) && got[0] == 0x5A);
    CHECK(safe_read(at + kPage - 8, got, sizeof got) && got[15] == 0x5A);  // lower in the same block, over two pages

    // Every way to give memory back right after a read of it (the check still believes it): false, no crash, and
    // the rest of the block and the page once it is there again still read.
    DWORD old = 0;
    CHECK(VirtualProtect(mem + kPage, kPage, PAGE_NOACCESS, &old));
    CHECK(!safe_read(at + kPage, got, sizeof got));
    CHECK(!safe_read(at + kPage - 8, got, sizeof got));
    CHECK(safe_read(at, got, sizeof got));
    CHECK(VirtualProtect(mem + kPage, kPage, PAGE_READWRITE, &old));
    CHECK(safe_read(at + kPage, got, sizeof got) && got[0] == 0x5A);
    CHECK(VirtualFree(mem + 2 * kPage, kPage, MEM_DECOMMIT));
    CHECK(!safe_read(at + 2 * kPage, got, sizeof got));
    CHECK(safe_read(at + 3 * kPage, got, sizeof got));
    CHECK(VirtualFree(mem, 0, MEM_RELEASE));
    for (int page = 0; page < 4; ++page) CHECK(!safe_read(at + page * kPage, got, sizeof got));
    CHECK(!safe_read(0, got, sizeof got));
}
