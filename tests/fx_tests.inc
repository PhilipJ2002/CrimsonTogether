// fx_shot.h, fx_state.h: arrows, thrown things, buffs, elemental states and the rope of the other player.
// Included from tests.cpp inside its anonymous namespace.

void test_fx_shots() {
    namespace fx = cdmp::fx;
    constexpr uint32_t kOwn = 0xA0100001, kCopy = 0xA010F001, kEnemy = 0xB0100223;
    fx::Bytes shot(396);
    for (size_t at : {0x00, 0x15, 0x76, 0x8E, 0x92, 0x9A}) fx::put(shot, at, kOwn);
    for (size_t at : {0x96, 0xF7}) fx::put(shot, at, kEnemy);
    fx::put(shot, fx::kShotInfo, uint32_t{0xF653A168});
    fx::put(shot, fx::kShotIndex, uint32_t{7});
    fx::put(shot, 0xBB, -7844.9f);
    fx::put(shot, 0x15B, uint32_t{0xB0112233});  // looks like an actor, is the hash of a name
    {
        const auto b = fx::clean_shot(fx::kOpCreateProjectile, shot, kOwn, kCopy);
        CHECK(b && b->size() == shot.size());
        for (size_t at : {0x00, 0x15, 0x76, 0x8E, 0x92, 0x9A}) CHECK(fx::get<uint32_t>(*b, at) == kCopy);
        for (size_t at : {0x96, 0xF7}) CHECK(fx::get<uint32_t>(*b, at) == 0);
        CHECK(fx::get<uint32_t>(*b, fx::kShotIndex) == 7 && fx::get<uint32_t>(*b, 0x15B) == 0xB0112233);
        CHECK(fx::clean_shot(fx::kOpCreateProjectile, *b, kCopy, kCopy) == b);  // the receiver's own look
    }
    const auto refused = [&](auto change) {
        fx::Bytes b = shot;
        change(b);
        return !fx::clean_shot(fx::kOpCreateProjectile, b, kOwn, kCopy);
    };
    CHECK(refused([&](fx::Bytes& b) { fx::put(b, 0x00, kEnemy); }));
    CHECK(refused([&](fx::Bytes& b) { fx::put(b, fx::kShotOwner, kEnemy); }));
    CHECK(refused([&](fx::Bytes& b) { fx::put(b, 0x14F, std::nanf("")); }));
    CHECK(refused([&](fx::Bytes& b) { fx::put(b, fx::kShotInfo, cdmp::loot::kProjectile); }));
    CHECK(refused([&](fx::Bytes& b) { fx::put(b, fx::kShotInfo, uint32_t{0}); }));  // then 396 B is no shape
    CHECK(refused([&](fx::Bytes& b) { b.pop_back(); }));
    CHECK(!fx::clean_shot(fx::kOpCreateProjectile, {}, kOwn, kCopy) && !fx::clean_shot(2352, shot, kOwn, kCopy));
    {   // a thrown thing: its shape and its size belong together
        fx::Bytes b(275);
        fx::put(b, 0, kOwn), fx::put(b, fx::kShotOwner, kOwn), b[fx::kShotShape] = 2;
        CHECK(fx::clean_shot(fx::kOpCreateProjectile, b, kOwn, kCopy));
        b[fx::kShotShape] = 3;
        CHECK(!fx::clean_shot(fx::kOpCreateProjectile, b, kOwn, kCopy));
        // The mod's default finishing hit comes in the same form, told apart by what it is: never shown.
        b[fx::kShotShape] = 2;
        CHECK(!fx::is_collision(b) && !fx::is_collision({}));
        fx::put(b, 0x6E, cdmp::loot::kProjectile);
        CHECK(fx::is_collision(b) && !fx::clean_shot(fx::kOpCreateProjectile, b, kOwn, kCopy));
    }
    {
        fx::Bytes b(fx::kGoneSize);
        fx::put(b, 0, kOwn), fx::put(b, fx::kGoneOwner, kOwn), fx::put(b, fx::kGoneIndex, uint32_t{7});
        const auto c = fx::clean_shot(fx::kOpRemoveProjectile, b, kOwn, kCopy);
        CHECK(c && fx::get<uint32_t>(*c, fx::kGoneOwner) == kCopy && fx::get<uint32_t>(*c, fx::kGoneIndex) == 7);
        fx::put(b, 0x4C, INFINITY);
        CHECK(!fx::clean_shot(fx::kOpRemoveProjectile, b, kOwn, kCopy));
    }
    const auto clock = [&](uint64_t theirs, int64_t shift, uint64_t due) {
        fx::Bytes b = shot;
        fx::put(b, fx::kShotClock, theirs);
        fx::set_shot_clock(b, shift, due);
        return fx::get<uint64_t>(b, fx::kShotClock);
    };
    CHECK(clock(90'000, -40'000, 50'300) == 50'000 && clock(90'000, 0, 50'300) == 50'300 && clock(0, -5, 50'300) == 50'300);
    fx::ShownShots shown;
    CHECK(shown.add(7) && !shown.add(7) && !shown.remove(8) && shown.remove(7) && !shown.remove(7) && shown.add(7));
    fx::PerSecond rate(2);
    CHECK(rate.take(5000) && rate.take(5000) && !rate.take(5999) && rate.take(6000));
}

void test_fx_states() {
    namespace fx = cdmp::fx;
    constexpr uint32_t kOwn = 0xA0100001, kCopy = 0xA010F001, kEnemy = 0xB0100223;
    {
        fx::Bytes buff(77);
        fx::put(buff, 0x00, kOwn), fx::put(buff, 0x1C, kOwn), fx::put(buff, 0x18, kEnemy), fx::put(buff, 0x21, kEnemy);
        fx::put(buff, fx::kBuffNumber, uint32_t{0xB0112233});  // only looks like an actor
        fx::put(buff, 0x39, uint64_t{90'000});
        const auto b = fx::clean_buff(buff, kCopy, -40'000, 50'300);
        CHECK(b && fx::get<uint32_t>(*b, fx::kBuffNumber) == 0xB0112233);
        for (size_t at : {0x00, 0x18, 0x1C, 0x21}) CHECK(fx::get<uint32_t>(*b, at) == kCopy);
        CHECK(fx::get<uint64_t>(*b, 0x39) == 50'000 && fx::get<uint64_t>(*b, 0x41) == 0);
        auto tagged = buff;
        tagged[0x21] = 1, fx::put(tagged, 0x22, kOwn);  // a tag byte, then the actor
        const auto t = fx::clean_buff(tagged, kCopy, 0, 0);
        CHECK(t && (*t)[0x21] == 1 && fx::get<uint32_t>(*t, 0x22) == kCopy);
        fx::put(buff, 0x00, kEnemy);  // not a player's
        CHECK(!fx::clean_buff(buff, kCopy, 0, 0) && !fx::clean_buff({}, kCopy, 0, 0));
    }
    {
        fx::Bytes wet(118);
        fx::put(wet, 0x00, kOwn), fx::put(wet, 0x26, kEnemy);
        CHECK(!fx::clean_element(wet, kOwn, kCopy));  // nothing changed
        wet[fx::kElementNow] = 2;
        const auto b = fx::clean_element(wet, kOwn, kCopy);
        CHECK(b && fx::get<uint32_t>(*b, 0x00) == kCopy && fx::get<uint32_t>(*b, 0x26) == kCopy);
        CHECK(fx::clean_element(*b, kCopy, kCopy) == b && !fx::clean_element(wet, kCopy, kCopy));
        fx::put(wet, 0x1A, std::nanf(""));
        CHECK(!fx::clean_element(wet, kOwn, kCopy));
    }
    {
        fx::Bytes rope(fx::kRopeSize);
        fx::put(rope, 0x00, kOwn), rope[fx::kRopeClass] = 2;
        fx::put(rope, fx::kRopePiece, uint64_t{0x8000000002000A29});
        fx::put(rope, fx::kRopePoint, 27.0f), fx::put(rope, fx::kRopePoint + 8, 30.4f);
        CHECK(fx::rope_needs_place(rope));
        auto other = rope;
        other[fx::kRopeScene + 15] = 1;  // a tree
        CHECK(!fx::rope_needs_place(other));
        other = rope, fx::put(other, fx::kRopePoint, -10731.0f);  // in the world already
        CHECK(!fx::rope_needs_place(other));
        other = rope, other[fx::kRopeClass] = 1, fx::put(other, fx::kRopeActor, kEnemy);
        CHECK(fx::rope_needs_place(other) && !fx::rope_needs_place({}));
        const auto b = fx::rope_at(other, {-10160.0f, 552.7f, -4540.0f});
        CHECK(b.size() == fx::kRopeSize && fx::get<uint32_t>(b, 0) == kOwn && b[fx::kRopeClass] == 2 &&
              fx::get<uint32_t>(b, fx::kRopeActor) == 0 && fx::get<uint64_t>(b, fx::kRopePiece) == ~uint64_t{0} &&
              fx::get<float>(b, fx::kRopePoint) == -10160.0f && fx::get<float>(b, fx::kRopePoint + 8) == -4540.0f);
        CHECK(!fx::rope_needs_place(b));
    }
    CHECK(fx::must_arrive(fx::kOpElement) && !fx::must_arrive(fx::kOpCreateProjectile));
}
