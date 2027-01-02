// What the host logs about a copied actor that it does not forward (common/person_log.h).
void test_person_log() {
    namespace pl = person_log;
    const std::map<uint32_t, uint32_t> theirs{{0xB0102222, 0xB01F0001}};
    const std::vector<uint8_t> msg{0x04, 0x22, 0x22, 0x10, 0xB0, 1, 2};
    const auto hit = pl::find_key(msg, theirs);
    CHECK(hit && hit->key == 0xB0102222 && hit->at == 1);
    CHECK(!pl::find_key(std::span(msg).first(4), theirs) && !pl::find_key({}, theirs));  // the key is cut short
    std::vector<uint8_t> deep(pl::kScanBytes, 0);
    deep.insert(deep.end(), msg.begin(), msg.end());
    CHECK(!pl::find_key(deep, theirs) && pl::find_key(deep, theirs, deep.size()));

    pl::Caps caps;
    for (uint32_t i = 0; i < pl::kPerOtherOp; ++i) CHECK(caps.take(1, false, true));
    CHECK(!caps.take(1, false, true));
    CHECK(caps.take(1, true, true) && caps.take(1, false, false));  // counted apart
    for (uint32_t i = 0; i < pl::kPerThingOp; ++i) CHECK(caps.take(pl::kOpUnequipItemOnlyAck, false, true));
    CHECK(!caps.take(pl::kOpUnequipItemOnlyAck, false, true));
    for (uint16_t op = 100; op < 1000; ++op) caps.take(op, false, true);
    CHECK(!caps.take(9999, false, true) && caps.take(9999, false, false) && !caps.full());  // enemies have their own
    for (uint16_t op = 100; op < 1000; ++op) caps.take(op, false, false);
    CHECK(caps.full());

    pl::Caps docked;  // what is docked at the sends takes no line from a thing loading
    while (docked.take(pl::kOpDockedAtSend, false, true)) {}
    CHECK(docked.take(pl::kOpActorLoadDataAck, false, true));

    pl::Caps told;  // one line for each thing said, however often
    for (uint32_t i = 0; i < 2 * pl::kPerThingOp; ++i) {
        CHECK(told.take(pl::kOpDoFrameEventReq, true, true, 7) == (i == 0));
    }
    for (uint64_t what = 100; what < 100 + pl::kPerEventOp - 1; ++what) {
        CHECK(told.take(pl::kOpDoFrameEventReq, true, true, what));
    }
    CHECK(!told.take(pl::kOpDoFrameEventReq, true, true, 9999));

    pl::Replaced replaced(4);  // one line for each (person, before, after); the last one is a carrier's
    CHECK(replaced.take(1, 0, 10, false) && !replaced.take(1, 0, 10, false) && !replaced.take(1, 0, 10, true));
    CHECK(replaced.take(1, 10, 0, false) && replaced.take(2, 0, 10, false));  // standing up from it, another person
    CHECK(!replaced.take(3, 0, 10, false) && replaced.take(3, 0, 10, true) && !replaced.take(4, 0, 10, true));

    std::vector<uint8_t> frame(hit_batch::kFrameHead, 0);
    frame[0] = 4;  // whole; accessor type 0, an action
    const uint64_t event = pl::frame_event_of(frame);
    auto other = frame;
    other[1] = 9;  // another actor, the same event
    CHECK(event && pl::frame_event_of(other) == event);
    other[hit_batch::kFrameAccessor + 8] = 1;  // another frame of the action
    CHECK(pl::frame_event_of(other) && pl::frame_event_of(other) != event);
    CHECK(!pl::frame_event_of(std::span(frame).first(hit_batch::kFrameAccessor)) && !pl::frame_event_of({}));
}
