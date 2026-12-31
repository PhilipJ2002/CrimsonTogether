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
