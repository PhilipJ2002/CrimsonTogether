// bag_dock.h: only the docking of the player's own "body" thing goes to the copy, under the copy's keys.

void test_bag_dock() {
    namespace bag = cdmp::bag;
    using V = std::vector<uint8_t>;
    const uint32_t player = 0xA0100001, body = 0xB010006B, other = 0xB0100002, as_player = 0xA010F001,
                   as_body = 0xB010F001;
    const auto words = [](V v, std::initializer_list<uint32_t> keys) {
        for (uint32_t k : keys) {
            for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(k >> (8 * i)));
        }
        return v;
    };
    const auto attach = [&](uint32_t parent, std::initializer_list<uint32_t> children) {
        V v = words({4}, {parent});
        v.push_back(1);
        return words(v, children);
    };

    const V off = words({}, {body, player});
    CHECK(bag::dock(bag::kOpDetach, off, player, body, as_player, as_body) == words({}, {as_body, as_player}));
    CHECK(!bag::dock(bag::kOpDetach, words({}, {other, player}), player, body, as_player, as_body));
    CHECK(!bag::dock(bag::kOpDetach, words({}, {body, other}), player, body, as_player, as_body));
    CHECK(!bag::dock(bag::kOpDetach, V(off.begin(), off.end() - 1), player, body, as_player, as_body));
    CHECK(!bag::dock(bag::kOpDetach, words(off, {0}), player, body, as_player, as_body));
    CHECK(!bag::dock(bag::kOpDetach, off, player, 0, as_player, as_body));  // no body load was seen

    CHECK(bag::dock(bag::kOpAttach, attach(player, {other, body}), player, body, as_player, as_body) ==
          attach(as_player, {as_body}));
    CHECK(!bag::dock(bag::kOpAttach, attach(player, {other}), player, body, as_player, as_body));
    CHECK(!bag::dock(bag::kOpAttach, attach(other, {body}), player, body, as_player, as_body));
    CHECK(!bag::dock(bag::kOpAttach, attach(player, {}), player, body, as_player, as_body));
    V cut = attach(player, {body});
    cut.pop_back();
    CHECK(!bag::dock(bag::kOpAttach, cut, player, body, as_player, as_body));
    V marker = attach(player, {body});
    marker[0] = 3;
    CHECK(!bag::dock(bag::kOpAttach, marker, player, body, as_player, as_body));
    CHECK(!bag::dock(2115, off, player, body, as_player, as_body));

    CHECK(bag::still_off(body, player, body) == off);
    CHECK(!bag::still_off(0, player, body));      // on us
    CHECK(!bag::still_off(other, player, body));  // a new load of ours
    CHECK(!bag::still_off(0, player, 0));
}
