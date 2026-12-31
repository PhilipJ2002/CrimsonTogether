// mod/game/layer_guard.h: when the step after an action start has to be left out, and which new-action
// flag is taken back.
void test_layer_guard() {
    namespace off = cdmp::game::build_4090;
    using cdmp::game::layer0_plays_nothing;
    uintptr_t layer[4] = {};
    uintptr_t control[off::kControl_Layer0 / 8 + 2] = {};
    const auto cc = reinterpret_cast<uintptr_t>(control);
    CHECK(layer0_plays_nothing(cc));  // no layer
    control[off::kControl_Layer0 / 8] = reinterpret_cast<uintptr_t>(layer);
    layer[off::kLayer_Current / 8] = 1;
    layer[off::kLayer_Playback / 8] = 1;
    CHECK(!layer0_plays_nothing(cc));
    layer[off::kLayer_Playback / 8] = 0;  // the empty action record, 31-12 13:06
    CHECK(layer0_plays_nothing(cc));
    layer[off::kLayer_Playback / 8] = 1;
    layer[off::kLayer_Current / 8] = 0;
    CHECK(layer0_plays_nothing(cc));
    CHECK(!layer0_plays_nothing(0));  // unreadable: the game's own business

    uint8_t flags[2] = {1, 1};
    uintptr_t frame[off::kLayerFlagsSlot / 8 + 1] = {};
    frame[off::kLayerFlagsSlot / 8] = reinterpret_cast<uintptr_t>(flags);
    cdmp::game::drop_new_action_flag(reinterpret_cast<uintptr_t>(frame), 1);
    CHECK(flags[0] == 1 && flags[1] == 0);  // only the empty layer's
    frame[off::kLayerFlagsSlot / 8] = 0;
    cdmp::game::drop_new_action_flag(reinterpret_cast<uintptr_t>(frame), 0);  // no array: nothing happens

    // The record pick: only a null record takes the layer out, and then the loop gets its current layer back.
    const auto fr = reinterpret_cast<uintptr_t>(frame);
    uintptr_t current = 0x1234567890;  // r13 holds a pointer on one path
    flags[0] = 1;
    frame[off::kLayerFlagsSlot / 8] = reinterpret_cast<uintptr_t>(flags);
    frame[off::kLayerCurrentSlot / 8] = 1;
    frame[0x48 / 8] = 0x1000;
    CHECK(!cdmp::game::leave_layer_as_it_is(fr, 0, current));  // a record: the game installs it
    CHECK(flags[0] == 1 && current == 0x1234567890);
    frame[0x48 / 8] = 0;
    CHECK(cdmp::game::leave_layer_as_it_is(fr, 0, current));
    CHECK(flags[0] == 0 && current == 1);
    frame[off::kLayerFlagsSlot / 8] = 0;
    current = 7;
    CHECK(!cdmp::game::leave_layer_as_it_is(fr, 0, current));  // no flag array: nothing is changed
    CHECK(current == 7);
}
