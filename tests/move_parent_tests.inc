// move_parent.h: a MoveData whose parent the copy cannot use.
// Included from tests.cpp inside its anonymous namespace.

std::vector<uint8_t> make_movedata(size_t base, const float world[3], const float local[3], bool parent) {
    namespace mp = cdmp::move_parent;
    std::vector<uint8_t> v(base + mp::kEnd + 16, 0x33);
    const float q[4] = {0.0f, 0.7071068f, 0.0f, 0.7071068f};
    std::memcpy(v.data() + base + mp::kWorldPos, world, 12);
    std::memcpy(v.data() + base + mp::kWorldRot, q, 16);
    std::memcpy(v.data() + base + mp::kLocalPos, local, 12);
    std::memset(v.data() + base + mp::kParent, parent ? 0x12 : 0xFF, 8);
    return v;
}

// enemy_copy_move.h: a Move for an enemy copy, built on the other player's last one.
void test_enemy_copy_place() {
    namespace ec = cdmp::enemy_copy;
    namespace mp = cdmp::move_parent;
    const float theirs[3] = {-10508.8f, 610.5f, -4396.1f}, seat[3] = {-0.03f, 1.32f, 0.67f};
    const float at[3] = {-10057.4f, 557.3f, -4626.0f}, turn[4] = {0.0f, 0.3409f, 0.0f, 0.9401f};
    float p[3], q[4];
    for (const bool riding : {false, true}) {
        auto v = make_movedata(0x8B, riding ? seat : theirs, theirs, riding);
        CHECK(ec::place(v, 0x8B, at, turn));
        CHECK(!mp::has_parent(v, 0x8B));
        // What the game shows: 1.0.0.4090 reads nothing else, and zero there is the map origin.
        CHECK(std::memcmp(v.data() + 0x8B + 0xC4, at, 12) == 0 && std::memcmp(v.data() + 0x8B + 0xB4, turn, 16) == 0);
        CHECK(std::memcmp(v.data() + 0x8B + mp::kWorldPos, at, 12) == 0);
        CHECK(v[0x8B - 1] == 0x33 && v[0x8B + mp::kEnd] == 0x33);
        CHECK(ec::shown(v, 0x8B, p, q) && p[0] == at[0] && p[2] == at[2] && q[1] == turn[1]);
    }
    // No place of its own: held by a player (relative to him), not a number, no rotation, too short.
    auto v = make_movedata(0, theirs, theirs, false);
    const float nan3[3] = {std::nanf(""), 1.0f, 2.0f}, none[4] = {0, 0, 0, 0};
    CHECK(ec::show(v, 0, seat, turn) && !ec::shown(v, 0, p, q));
    CHECK(ec::show(v, 0, nan3, turn) && !ec::shown(v, 0, p, q));
    CHECK(ec::show(v, 0, at, none) && !ec::shown(v, 0, p, q));
    std::vector<uint8_t> small(mp::kEnd - 1);
    CHECK(!ec::place(small, 0, at, turn) && !ec::show(small, 0, at, turn) && !ec::shown(small, 0, p, q));
}

void test_move_parent() {
    namespace mp = cdmp::move_parent;
    {   // A rider's own transform (31-12) is its seat; the loading park and a real place are not.
        const float seat[3] = {-0.1f, 1.5f, 0.5f}, park[3] = {0.0f, 1000.0f, 0.0f};
        const float road[3] = {-10292.4f, 544.3f, -4228.4f};
        CHECK(mp::is_seat(seat) && !mp::is_seat(park) && !mp::is_seat(road));
    }
    {   // The sender's filler Move (31-12): on a mount our place stays out of the seat and the horse's place.
        const float seat[3] = {0.0f, 1.54f, 0.6f}, horse[3] = {-10581.8f, 558.0f, -4303.1f};
        const float shown[3] = {-10581.3f, 559.6f, -4303.5f}, went[3] = {-10580.3f, 559.6f, -4302.5f};
        const float rot[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        for (const bool riding : {false, true}) {
            auto v = make_movedata(0, riding ? seat : shown, riding ? horse : shown, riding);
            std::memcpy(v.data() + mp::kShownPos, shown, 12);
            CHECK(mp::world_at(v) == (riding ? mp::kShownPos : mp::kWorldPos));
            CHECK(mp::move_to(v, went, rot));
            CHECK(std::memcmp(v.data() + mp::kShownPos, went, 12) == 0);
            float w[3], l[3];
            std::memcpy(w, v.data() + mp::kWorldPos, 12);
            std::memcpy(l, v.data() + mp::kLocalPos, 12);
            if (riding) {  // the seat as it was, the horse 1 m along both ways with us, still on it
                CHECK(std::memcmp(w, seat, 12) == 0 && mp::has_parent(v, 0));
                CHECK(std::fabs(l[0] - (horse[0] + 1.0f)) < 0.01f && std::fabs(l[1] - horse[1]) < 0.01f &&
                      std::fabs(l[2] - (horse[2] + 1.0f)) < 0.01f);
            } else {
                CHECK(std::memcmp(w, went, 12) == 0 && std::memcmp(l, went, 12) == 0);
            }
        }
        std::vector<uint8_t> small(mp::kEnd - 1);
        CHECK(!mp::move_to(small, went, rot));
    }
    {   // 0.5.78 ride follow exit: no reload when the copy already stands where they got off
        const float off[3] = {-10215.4f, 1820.2f, -4066.6f};
        const float near_[3] = {-10217.0f, 1819.9f, -4069.0f};      // 2.9 m
        const float far_[3] = {-10230.0f, 1820.0f, -4066.6f};       // 14.6 m
        const float origin[3] = {0.5f, 2.0f, -0.3f};
        const float k = mp::follow_exit_keep(near_, off, 4.0f);
        CHECK(k > 2.8f && k < 3.0f);
        CHECK(mp::follow_exit_keep(far_, off, 4.0f) < 0.0f);
        CHECK(mp::follow_exit_keep(origin, off, 4.0f) < 0.0f);     // copy frozen at the origin: reload
        CHECK(mp::follow_exit_keep(nullptr, off, 4.0f) < 0.0f);    // copy not in the world: reload
        CHECK(mp::follow_exit_keep(near_, origin, 4.0f) < 0.0f);   // their place unknown: not kept
        const float high[3] = {-10215.4f, 1850.0f, -4066.6f};      // height ignored (ground distance)
        CHECK(mp::follow_exit_keep(high, off, 4.0f) == 0.0f);
    }
    const float world[3] = {-12414.2f, 350.4f, -14488.5f};
    const float on_horse[3] = {0.0f, 1.6f, -0.2f};
    const float turn[4] = {0.0f, 0.3409f, 0.0f, 0.9401f};
    auto shows = [](const std::vector<uint8_t>& v, size_t base, const float at[3]) {
        return std::memcmp(v.data() + base + mp::kShownPos, at, 12) == 0;
    };
    {   // Rider on a horse that is not here: Path.local = world, no parent, and shown there.
        auto v = make_movedata(0x8B, world, on_horse, true);
        CHECK(mp::has_parent(v, 0x8B));
        CHECK(mp::flatten(v, 0x8B, nullptr));
        CHECK(!mp::has_parent(v, 0x8B));
        float l[3], s[3];
        std::memcpy(l, v.data() + 0x8B + mp::kLocalPos, 12);
        std::memcpy(s, v.data() + 0x8B + mp::kLocalScale, 12);
        CHECK(l[0] == world[0] && l[1] == world[1] && l[2] == world[2]);
        CHECK(s[0] == 1.0f && s[2] == 1.0f);
        CHECK(std::memcmp(v.data() + 0x8B + mp::kLocalRot, v.data() + 0x8B + mp::kWorldRot, 16) == 0);
        CHECK(shows(v, 0x8B, world) &&
              std::memcmp(v.data() + 0x8B + mp::kShownRot, v.data() + 0x8B + mp::kWorldRot, 16) == 0);
        CHECK(v[0x8B + mp::kPathWorld] == 0 && v[0x8B + mp::kEnd] == 0x33);
    }
    {   // A horse's Move made from its rider's (Path.local is the horse), a seated player's from their last walking one.
        for (const bool parent : {true, false}) {
            auto v = make_movedata(0, on_horse, world, parent);
            CHECK(mp::place(v, 0, world, turn) && !mp::has_parent(v, 0) && shows(v, 0, world));
            CHECK(std::memcmp(v.data() + mp::kShownRot, turn, 16) == 0);
            CHECK(std::memcmp(v.data() + mp::kWorldPos, world, 12) == 0);
        }
    }
    {   // Enemy grabbed by the player: its world position is relative too; the last real one stands in.
        const float rel[3] = {0.0f, -0.1f, -0.9f};
        auto v = make_movedata(0, rel, rel, true);
        CHECK(mp::flatten(v, 0, world));
        const auto p = mp::world_pos(v, 0);
        CHECK(p && (*p)[0] == world[0] && (*p)[2] == world[2] && shows(v, 0, world));
    }
    {   // No parent, at the origin: fixed only with a real last position.
        const float zero[3] = {0.0f, 0.0f, 0.0f};
        auto v = make_movedata(0, zero, zero, false);
        CHECK(!mp::fix_origin(v, 0, nullptr));
        CHECK(!mp::fix_origin(v, 0, zero));
        CHECK(mp::fix_origin(v, 0, world));
        float l[3];
        std::memcpy(l, v.data() + mp::kLocalPos, 12);
        CHECK(l[0] == world[0] && shows(v, 0, world));
        auto w = make_movedata(0, world, world, false);
        CHECK(!mp::fix_origin(w, 0, world));  // a real position stays
    }
    {   // Too short: untouched.
        std::vector<uint8_t> v(0x40, 0xFF);
        CHECK(!mp::flatten(v, 0, nullptr) && !mp::fix_origin(v, 0, world) && !mp::place(v, 0, world, turn));
        CHECK(!mp::has_parent(v, 0));
    }
    // 0.5.94: ride-follow reload backoff after reloads that end at the map origin.
    CHECK(mp::follow_reload_gap_ms(0) == 4000 && mp::follow_reload_gap_ms(1) == 4000);
    CHECK(mp::follow_reload_gap_ms(2) == 8000 && mp::follow_reload_gap_ms(3) == 16000);
    CHECK(mp::follow_reload_gap_ms(4) == 32000 && mp::follow_reload_gap_ms(5) == 60000);
    CHECK(mp::follow_reload_gap_ms(6) == 60000 && mp::follow_reload_gap_ms(1000) == 60000);
    CHECK(mp::follow_reload_gap_ms(3, 1000, 5000) == 4000 && mp::follow_reload_gap_ms(9, 1000, 5000) == 5000);
    // 0.5.95: "behind" reloads stop once reloads in this game fail more than they work.
    CHECK(mp::follow_behind_reload_ok(0, 0) && mp::follow_behind_reload_ok(5, 0));
    CHECK(!mp::follow_behind_reload_ok(0, 1) && !mp::follow_behind_reload_ok(1, 1));
    CHECK(mp::follow_behind_reload_ok(2, 1) && !mp::follow_behind_reload_ok(3, 7));
}
