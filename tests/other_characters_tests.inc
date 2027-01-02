// [coop] other_characters: the other player's character is loaded in slot 0, and the sender goes back to a kept load
// when the controlled actor stays another of its players.

static std::vector<uint8_t> character_load(uint8_t user_type, uint8_t player_type, uint8_t slot) {
    std::vector<uint8_t> v;
    const auto record = [&](uint8_t type, uint32_t key, uint32_t owner, uint8_t index) {
        const uint16_t len = 40;
        const size_t at = v.size();
        v.resize(at + 2 + len);
        std::memcpy(v.data() + at, &len, 2);
        v[at + 2] = type;
        std::memcpy(v.data() + at + 3, &key, 4);
        std::memcpy(v.data() + at + 7, &owner, 4);
        v[at + 11] = index;
    };
    record(user_type, 0x9010F001, 0, 0);
    record(player_type, 0xA010F001, 0x9010F001, slot);
    return v;
}

void test_other_characters() {
    namespace lr = cdmp::net::load_records;
    auto five = character_load(0, 1, 5);
    CHECK(lr::player_to_first_slot(five) == 5 && five == character_load(0, 1, 0));
    CHECK(lr::player_to_first_slot(five) == 0 && five == character_load(0, 1, 0));
    for (auto bad : {character_load(0, 1, 100), character_load(0, 5, 5), character_load(1, 1, 5)}) {
        const auto was = bad;
        CHECK(lr::player_to_first_slot(bad) == -1 && bad == was);
    }
    auto cut = character_load(0, 1, 5);
    cut.pop_back();
    CHECK(lr::player_to_first_slot(cut) == -1);

    std::vector<uint8_t> act(8, 0);
    const uint32_t actor = 0xA0100006;
    std::memcpy(act.data(), &actor, 4);
    CHECK(cdmp::action_of(act, actor) && !cdmp::action_of(act, actor - 5));
    CHECK(!cdmp::action_of({}, actor) && !cdmp::action_of({6, 0, 16}, actor));

    using Kept = cdmp::OtherCharacters<int>;
    const uint32_t kliff = 0xA0100001, damiane = 0xA0100006, horse = 0xB0100002;
    Kept kept;
    const auto looks = [&](uint32_t controlled, uint32_t current) {
        for (int i = 1; i < Kept::kLooks; ++i) CHECK(!kept.follow(controlled, current));
        return kept.follow(controlled, current);
    };
    CHECK(!looks(kliff, damiane));  // nothing kept
    kept.keep(kliff, 1);
    kept.keep(kliff, 2);  // a newer one replaces it
    CHECK(!looks(horse, damiane) && !looks(0, damiane) && !looks(damiane, damiane) && !looks(kliff, 0));
    CHECK(!kept.follow(kliff, damiane) && !kept.follow(horse, damiane));  // a look elsewhere starts the count again
    const auto back = looks(kliff, damiane);
    CHECK(back && back->first == kliff && back->second == 2);
    CHECK(!looks(kliff, damiane));  // taken
    for (uint32_t i = 0; i <= Kept::kKept; ++i) kept.keep(kliff + i, static_cast<int>(i));
    CHECK(!looks(kliff, damiane + 100));  // the oldest went
    CHECK(looks(kliff + 1, damiane + 100));
}
