// log_mark.h: the message of a mark, and which press makes one.
void test_log_mark() {
    namespace lm = cdmp::log_mark;
    const auto b = lm::encode({7, 50527512});
    const auto m = lm::decode(b);
    CHECK(m && m->number == 7 && m->time_ms == 50527512);
    CHECK(m && lm::clock_text(m->time_ms) == "14:02:07.512");
    CHECK(!cdmp::quick_chat::decode(b));  // older builds drop it
    CHECK(!lm::decode(cdmp::quick_chat::encode({})));
    CHECK(!lm::decode(std::vector<uint8_t>(b.begin(), b.end() - 1)));
    CHECK(!lm::decode(lm::encode({0, 1})));
    CHECK(!lm::decode(lm::encode({lm::kMaxNumber + 1, 1})));
    CHECK(!lm::decode(lm::encode({1, lm::kDayMs})));

    lm::Press p;
    uint32_t t = 100000;
    CHECK(p.step(true, false, t));  // the keys at once
    CHECK(!p.step(true, false, t += 10));
    CHECK(!p.step(false, false, t += 10));
    int marks = 0;
    for (int i = 0; i < 99; ++i) marks += p.step(false, true, t += 10);
    CHECK(marks == 0);  // not yet a second
    for (int i = 0; i < 200; ++i) marks += p.step(false, true, t += 10);
    CHECK(marks == 1);  // once, however long they stay in
    CHECK(!p.step(false, false, t += 10));
    CHECK(!p.step(false, true, t += 10));
    CHECK(!p.step(false, true, t += 5000));  // a hitch does not count as holding
    for (int i = 0; i < 90; ++i) marks += p.step(false, true, t += 10);
    CHECK(marks == 2);
}
