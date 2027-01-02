// common/subtitle.h: what of a game's subtitle line reaches the other player's overlay.
void test_subtitles() {
    namespace st = cdmp::subtitle;
    CHECK(st::clean("Well met.", 100) == "Well met.");
    CHECK(st::clean("  <PAColor0xffe9bd23>Old\xE2\x80\x99 Tom<PAOldColor>:<br/>\r\n go \xE2\x80\xA6 ", 100) ==
          "Old' Tom : go ...");
    CHECK(st::clean("2 < 3", 100) == "2 < 3");                        // no '>' after it: not markup
    CHECK(st::clean("a\x01\xFF\xC0\xAF\xED\xA0\x80z\xC3", 100) == "a z");  // control, not UTF-8, cut off
    CHECK(st::clean("ab\xC3\xA9", 3) == "ab");                        // never half a letter
    CHECK(st::clean("ab\xC3\xA9", 4) == "ab\xC3\xA9");

    const st::Line line{"Merchant", "Buy something?"};
    const auto bytes = st::encode(line);
    CHECK(st::decode(bytes) == line);
    CHECK(st::shown(line) == "Merchant: Buy something?" && st::shown({"", "Hm."}) == "Hm.");
    auto bad = bytes;
    bad.pop_back();
    CHECK(!st::decode(bad));
    bad = bytes;
    bad.push_back('x');
    CHECK(!st::decode(bad));
    bad = bytes;
    bad[0] = 200;  // a name longer than the message
    CHECK(!st::decode(bad) && !st::decode({}) && !st::decode({0, 0, 0}));
    // The longest there is comes through whole.
    const st::Line big{std::string(st::kMaxWho, 'n'), std::string(st::kMaxText, 't')};
    CHECK(st::decode(st::encode(big)) == big);
    CHECK(st::banner_ms("Hm.") == 4000 && st::banner_ms(std::string(600, 'a')) == 15000);

    st::Recent own;
    own.add(line, 1000);
    CHECK(own.has(line, 1000 + st::kOwnMs - 1) && !own.has(line, 1000 + st::kOwnMs));
    CHECK(!own.has({"Merchant", "Something else"}, 1000));
}

void test_mouth_step() {
    namespace vl = cdmp::voice_line;
    const vl::Mouth none{}, first{1, 7, 1000}, second{2, 8, 1500};
    const auto is = [](vl::MouthStep s, bool close, bool open) { return s.close == close && s.open == open; };
    CHECK(is(vl::mouth_step(none, none, 0, 0, 1000), false, false));
    CHECK(is(vl::mouth_step(first, none, 0, 0, 1010), false, true));   // asked: opened
    CHECK(is(vl::mouth_step(first, first, 1, 0, 2000), false, false)); // moving while the sound goes
    CHECK(is(vl::mouth_step(first, first, 1, 1, 2000), true, false));  // its sound is over
    CHECK(is(vl::mouth_step(second, first, 1, 0, 1510), true, true));  // a newer line takes over
    CHECK(is(vl::mouth_step(first, first, 1, 0, 1000 + vl::kMouthMaxMs), true, false));
    CHECK(is(vl::mouth_step(first, none, 1, 0, 1010), false, false));  // tried once, not again
    CHECK(is(vl::mouth_step(first, none, 0, 1, 1010), false, false));  // over before a frame saw it
    CHECK(is(vl::mouth_step(first, none, 0, 0, 1000 + vl::kMouthStartMs), false, false));
}

// common/voice_line.h: which voice file a sound post names, and what reaches the other player of it.
void test_voice_line() {
    namespace vl = cdmp::voice_line;
    CHECK(vl::stem(L"npc_01_Greet (2).wem") == "npc_01_Greet (2)");
    CHECK(vl::stem(L"npc.ogg").empty() && vl::stem(L".wem").empty() && vl::stem(L"a\u00E9.wem").empty());
    for (const char* bad : {"", "..", "a..b", ".a", " a", "a ", "a/b", "a\\b", "c:a", "a\tb", "a*", "a?"}) {
        CHECK(!vl::name_ok(bad));
    }
    CHECK(vl::name_ok(std::string(vl::kMaxName, 'a')) && !vl::name_ok(std::string(vl::kMaxName + 1, 'a')));

    const vl::Line line{0x89ABCDEF, "npc_01_Greet"};
    const auto bytes = vl::encode(line);
    const auto back = vl::decode(bytes);
    CHECK(back && back->event == line.event && back->name == line.name);
    CHECK(vl::is_want(vl::encode_want()) && !vl::is_want(bytes) && !vl::decode(vl::encode_want()));
    auto bad = bytes;
    bad.pop_back();
    CHECK(!vl::decode(bad));
    bad = bytes;
    bad.push_back('x');
    CHECK(!vl::decode(bad) && !vl::decode({}) && !vl::decode({1, 0, 0, 0, 0, 0}));
    CHECK(!vl::decode(vl::encode({0, "a"})) && !vl::decode(vl::encode({1, "..\\a"})));

    // Without the speaker's spot: the bytes 0.7.0 sends. With it: three floats more, whole and finite.
    CHECK((vl::encode({0x01020304, "ab"}) == std::vector<uint8_t>{1, 4, 3, 2, 1, 2, 'a', 'b'}));
    CHECK(back && !back->from);
    const auto spotted = vl::encode({line.event, line.name, cdmp::proto::Vec3{-8123.5f, 412.25f, 0.5f}});
    CHECK(spotted.size() == bytes.size() + 12 && std::equal(bytes.begin(), bytes.end(), spotted.begin()));
    const auto there = vl::decode(spotted);
    CHECK(there && there->name == line.name && there->from && there->from->x == -8123.5f && there->from->y == 412.25f &&
          there->from->z == 0.5f);
    bad = spotted;
    bad.pop_back();
    CHECK(!vl::decode(bad));
    bad = spotted;
    bad.push_back(0);
    CHECK(!vl::decode(bad));
    for (const float v : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        CHECK(!vl::decode(vl::encode({1, "a", cdmp::proto::Vec3{1, v, 1}})));
    }
    // A peer of another build gets 0.7.0's bytes; the wish and a line with no spot stay as they are.
    CHECK(vl::without_spot(spotted) == bytes && vl::without_spot(bytes) == bytes);
    CHECK(vl::without_spot(vl::encode_want()) == vl::encode_want());

    // The speaker 3 m east of us and 4 m north: as far from where the sound engine has our character.
    const cdmp::proto::Vec3 us{1000, 50, 2000}, speaker{1003, 50, 2004};
    const std::array<double, 3> ours{10, 1, 20}, camera{10, 3, 25};
    const auto at_them = vl::spot(speaker, us, ours, camera);
    CHECK(at_them && *at_them == (std::array<double, 3>{13, 1, 24}));
    CHECK(!vl::spot({1000 + vl::kEarshot + 1, 50, 2000}, us, ours, camera));  // out of earshot
    CHECK(!vl::spot(speaker, us, {0, 0, 0}, {1000, 50, 2000}));               // an object never positioned
    CHECK(!vl::spot(speaker, us, {std::numeric_limits<double>::quiet_NaN(), 1, 20}, camera));

    // Only our own game's voice events, or what it posts instead of one, are ever posted for them. The table holds
    // the game's keys (11, 22); what comes over is Wwise's id of the event (here the key times 100).
    const uint32_t table[] = {0, 11, 22};
    const auto at = [&](size_t i) { return table[i]; };
    const auto id = [](uint32_t key) { return key * 100; };
    const auto instead = [](uint32_t key) { return key == 22 ? 23u : 0u; };
    CHECK(vl::voice_key(1100, 3, at, id, instead) == 11 && vl::voice_key(2200, 3, at, id, instead) == 22 &&
          vl::voice_key(2300, 3, at, id, instead) == 23);
    CHECK(!vl::voice_key(11, 3, at, id, instead) && !vl::voice_key(1200, 3, at, id, instead) &&
          !vl::voice_key(0, 3, at, id, instead) && !vl::voice_key(2200, 2, at, id, instead));

    vl::Names said;
    said.add("a", 1000);
    CHECK(said.has("a", 1999, 1000) && !said.has("a", 2000, 1000) && !said.has("b", 1000, 1000));
    CHECK(said.has("a", 1000, 1000, true) && !said.has("a", 1000, 1000));
    for (size_t i = 0; i <= vl::Names::kMax; ++i) said.add(std::to_string(i), 0);
    CHECK(!said.has("0", 0, 1000) && said.has("1", 0, 1000));
    std::optional<cdmp::proto::Vec3> from;
    said.add("b", 0, cdmp::proto::Vec3{7, 8, 9});
    CHECK(said.has("b", 0, 1000, true, &from) && from && from->z == 9);
    CHECK(said.has("2", 0, 1000, false, &from) && !from);  // one added without a spot clears it
}
