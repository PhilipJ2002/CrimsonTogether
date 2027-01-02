// load_records.h: the other player's pet load becomes the copy's only when it is a plain one, and RelKind::Pet
// carries it. The load here has the shape of the horse's (no pet load was ever looked at byte by byte).

static std::vector<uint8_t> pet_load(uint32_t user, uint32_t player, uint32_t pet) {
    std::vector<uint8_t> v;
    const auto u8 = [&](uint8_t x) { v.push_back(x); };
    const auto raw = [&](const void* p, size_t n) {
        v.insert(v.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
    };
    const auto u16 = [&](uint16_t x) { raw(&x, 2); };
    const auto u32 = [&](uint32_t x) { raw(&x, 4); };
    u16(9), u8(0), u32(user), u32(0);
    const size_t len_at = v.size();
    u16(0), u8(6), u32(pet), u32(user), u8(3);
    u32(player), u32(0xB0100AAA), u32(pet);  // party list
    v.resize(v.size() + 200);
    const float pos[3] = {10.0f, 20.0f, 30.0f}, rot[4] = {0, 0, 0, 1}, scale[3] = {1, 1, 1};
    raw(pos, 12), raw(rot, 16), raw(scale, 12);
    for (int i = 0; i < 8; ++i) u8(0xFF);
    v.resize(v.size() + 100);
    const auto len = static_cast<uint16_t>(v.size() - len_at - 2);
    std::memcpy(v.data() + len_at, &len, 2);
    return v;
}

void test_pet_copy() {
    namespace lr = cdmp::net::load_records;
    const uint32_t user = 0x90100000, player = 0xA0100001, pet = 0xB0100002;
    const float to[3] = {1.0f, 2.0f, 3.0f};
    auto good = pet_load(user, player, pet);
    CHECK(lr::make_pet_copy(good, user, player, pet, to).empty());
    const auto chain = lr::record_chain(good);
    CHECK(chain && chain->size() == 2 && (*chain)[1].key == lr::kPetCopy && (*chain)[1].owner == lr::kCopyUser);
    float at[3];
    std::memcpy(at, good.data() + good.size() - 100 - 8 - 12 - 16 - 12, 12);
    CHECK(at[0] == 1.0f && at[1] == 2.0f && at[2] == 3.0f);

    auto named = pet_load(user, player, pet);  // 2 + 9, then the second record's length and body
    const uint32_t who = 0x00030201;
    std::memcpy(named.data() + 2 + 9 + 2 + 0x16, &who, 4);
    CHECK(lr::character_key(named) == who);
    named.pop_back();
    CHECK(!lr::character_key(named) && !lr::character_key({}));

    auto other = pet_load(user, player, pet);
    const uint32_t ours = 0xB0100003;  // e.g. a horse of theirs: an actor of ours may have that key here
    std::memcpy(other.data() + 60, &ours, 4);
    CHECK(lr::make_pet_copy(other, user, player, pet, to).find("0xB0100003 at +0x3C") != std::string::npos);
    auto wrong_type = pet_load(user, player, pet);
    wrong_type[13] = 5;
    CHECK(!lr::make_pet_copy(wrong_type, user, player, pet, to).empty());
    auto cut = pet_load(user, player, pet);
    cut.pop_back();
    CHECK(!lr::make_pet_copy(cut, user, player, pet, to).empty());
    auto mod_key = pet_load(user, player, lr::kPetCopy);
    CHECK(!lr::make_pet_copy(mod_key, user, player, lr::kPetCopy, to).empty());

    proto::PetInfo info{user, player, pet, {1, 2, 3}, pet_load(user, player, pet)};
    auto bytes = proto::encode_pet(info);
    const auto back = proto::decode_pet(bytes);
    CHECK(back && back->pet_key == pet && back->pos.z == 3 && back->load == info.load);
    bytes.pop_back();
    CHECK(!proto::decode_pet(bytes));
    CHECK(proto::decode_pet(proto::encode_pet({})) && !proto::decode_pet(proto::encode_pet({1, 2, 3, {}, {1, 2}})));
}
