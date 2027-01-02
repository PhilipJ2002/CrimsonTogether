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
}
