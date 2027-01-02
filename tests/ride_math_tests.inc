void test_ride_math() {
    namespace rm = cdmp::ride_math;
    // Numbers from the logs of 31-12. Riding ones by name, and what every standing or walking one plays.
    for (uint32_t id : {0x91605616u, 0x99826678u, 0x375D7006u, 0xC6DDF6E0u, 0x2314EBB4u, 0x4C56378Eu, 0xF79C7424u}) {
        CHECK(rm::is_ride_action(id));
    }
    for (uint32_t id : {0x26107D3Cu, 0x25DC7FB9u, 0x27FE18E9u, 0x5CC91323u, 0xB5713BEAu, 0xACE437CDu, 0u}) {
        CHECK(!rm::is_ride_action(id));
    }
    // The host's seven layout checks: seat (+0x04), Path.local (+0x4C), where the guest's state said they were.
    // The horse is under them, so Path.local is the horse and the seat adds up to the rider.
    struct {
        rm::V3 seat, horse, state;
    } const seen[] = {
        {{-0.03f, 1.32f, 0.67f}, {-10508.51f, 609.17f, -4396.73f}, {-10508.8f, 610.5f, -4396.1f}},
        {{0.00f, 1.58f, 0.55f}, {-10071.27f, 543.90f, -4565.94f}, {-10070.8f, 545.5f, -4566.1f}},
        {{0.00f, 1.55f, 0.52f}, {-10077.60f, 543.44f, -4564.72f}, {-10077.4f, 545.0f, -4565.2f}},
        {{0.05f, 1.64f, 0.56f}, {-10154.80f, 547.92f, -4522.71f}, {-10153.8f, 549.6f, -4522.9f}},
        {{0.03f, 1.66f, 0.53f}, {-10212.28f, 538.02f, -4497.63f}, {-10212.0f, 539.8f, -4498.3f}},
        {{-0.22f, 1.50f, 0.55f}, {-10370.53f, 535.95f, -4346.74f}, {-10369.8f, 537.6f, -4346.3f}},
        {{-0.02f, 1.28f, 0.85f}, {-10468.27f, 593.38f, -4435.49f}, {-10467.5f, 594.4f, -4433.9f}},
    };
    for (const auto& s : seen) {
        // The log has no rotation: the horse turned the way that puts the seat towards their state position.
        const float yaw = std::atan2(s.state.x - s.horse.x, s.state.z - s.horse.z) - std::atan2(s.seat.x, s.seat.z);
        const rm::Q q{0.0f, std::sin(yaw / 2), 0.0f, std::cos(yaw / 2)};
        CHECK(rm::agrees(s.horse, s.state));
        const auto at = rm::on_parent({s.horse, q}, {s.seat, {}}, s.state);
        CHECK(std::fabs(at.p.y - s.state.y) < 0.35f && std::hypot(at.p.x - s.state.x, at.p.z - s.state.z) < 1.1f);
        CHECK(std::fabs(at.q.y - q.y) < 1e-4f && std::fabs(at.q.w - q.w) < 1e-4f);
    }
    // A Move of getting off: 11,080 m away with the height doubled. No place for the rider or the horse.
    const rm::V3 state{-10107.9f, 545.2f, -4540.1f}, far_off{-11895.9f, 1090.4f, -15475.2f};
    CHECK(!rm::agrees(far_off, state));
    CHECK(rm::on_parent({far_off, {}}, {{0.0f, 1.3f, 0.6f}, {}}, state).p.z == state.z);
    // The seat alone (their first Move on it, the parent not named yet) and NaN are none either.
    CHECK(!rm::agrees({-0.45f, 0.72f, 0.35f}, state) && !rm::agrees({std::nanf(""), 545.2f, -4540.1f}, state));
    // No usable rotation: their state position, standing straight.
    const auto bare = rm::on_parent({{-10108.0f, 544.0f, -4540.0f}, {0, 0, 0, 0}}, {}, state);
    CHECK(bare.p.x == state.x && bare.q.w == 1.0f);
    // A gallop (20 m/s) seen a second late still agrees.
    CHECK(rm::agrees({-10087.9f, 545.2f, -4540.1f}, state));
    // In the saddle (host and horse, 31-12), and not: on foot beside it, up but away from it, climbed far above
    // it, horse unknown.
    const rm::V3 horse{-10598.55f, 557.06f, -4309.01f}, up{-10599.2f, 558.7f, -4309.2f};
    CHECK(rm::in_saddle(up, horse));
    CHECK(!rm::in_saddle({up.x, horse.y, up.z}, horse) && !rm::in_saddle({up.x + 3.0f, up.y, up.z}, horse));
    CHECK(!rm::in_saddle({up.x, horse.y + 30.0f, up.z}, horse));
    CHECK(!rm::in_saddle(up, {std::nanf(""), std::nanf(""), std::nanf("")}) && !rm::in_saddle(far_off, horse));
    // A horse sent to where its rider sits and back, for one place or two; one that stays or goes on is not.
    const rm::V3 at{-10581.8f, 558.0f, -4303.1f}, seat{-10581.3f, 559.6f, -4303.5f}, on{-10580.8f, 558.0f, -4303.1f};
    const rm::V3 once[] = {{}, at, seat}, twice[] = {at, seat, seat}, still[] = {{}, at, at}, gone[] = {at, seat, on};
    CHECK(rm::there_and_back(once, 3, at) && rm::there_and_back(twice, 3, at));
    CHECK(!rm::there_and_back(still, 3, at) && !rm::there_and_back(once, 3, seat) && !rm::there_and_back(gone, 3, on));
}

void test_enemy_ride_filter() {
    namespace el = cdmp::enemy_load;
    std::vector<bool> keep;
    CHECK(el::ride_filter({}, keep) == el::RideFilter::Load && keep.empty());
    CHECK(el::ride_filter({false, false}, keep) == el::RideFilter::Load && keep[0] && keep[1]);
    CHECK(el::ride_filter({false, true}, keep) == el::RideFilter::Wait);   // riding now: wait
    CHECK(el::ride_filter({true, true, false}, keep) == el::RideFilter::Load && !keep[0] && !keep[1] && keep[2]);
    CHECK(el::ride_filter({true}, keep) == el::RideFilter::Wait);
    // A calm enemy on foot plays wait_default, one of the riding ids: it loads. On a horse it does not.
    CHECK(!el::is_riding(true, 0xFFFFFFFFu, false) && !el::is_riding(true, 0, false));
    CHECK(el::is_riding(true, 0xB0100ABCu, false));
    CHECK(!el::is_riding(true, 0xA010F001u, true));    // held by the other player
    CHECK(!el::is_riding(false, 0xB0100ABCu, false));  // no riding id: as before
}
