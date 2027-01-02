// pad_state.h: the reports of PlayStation pads, and which button the revive prompt shows.
void test_pad() {
    namespace pd = cdmp::pad;
    CHECK(pd::sony_pad(L"\\\\?\\hid#vid_054c&pid_0ce6&mi_03#8&1#{4d1e55b2}") == pd::Sony::DualSense);
    CHECK(pd::sony_pad(L"\\\\?\\hid#{00001124-0000}_vid&0002054c_pid&09cc#8&1#{4d1e55b2}") == pd::Sony::DualShock4);
    CHECK(pd::sony_pad(L"\\\\?\\hid#vid_045e&pid_028e&ig_00#8&1#{4d1e55b2}") == pd::Sony::None);
    CHECK(pd::sony_pad(L"\\\\?\\hid#vid_054c&pid_0c") == pd::Sony::None);

    // A pad at rest, then with cross down, in each of the five layouts: number, size, sticks at, buttons at.
    struct Layout { pd::Sony pad; uint8_t id, second; size_t size, sticks, buttons; };
    for (const Layout& l : {Layout{pd::Sony::DualSense, 0x01, 128, 64, 1, 8}, Layout{pd::Sony::DualSense, 0x01, 128, 78, 1, 5},
                            Layout{pd::Sony::DualSense, 0x31, 0x10, 78, 2, 9}, Layout{pd::Sony::DualShock4, 0x01, 128, 64, 1, 5},
                            Layout{pd::Sony::DualShock4, 0x11, 0xC0, 547, 3, 7}}) {
        std::vector<uint8_t> r(l.size, 0);
        r[0] = l.id;
        r[1] = l.second;
        for (size_t i = 0; i < 4; ++i) r[l.sticks + i] = 128;
        r[l.buttons] = 0x08;
        auto got = pd::sony_report(l.pad, r);
        CHECK(got && !got->revive && !got->used);
        r[l.buttons] = 0x28;
        got = pd::sony_report(l.pad, r);
        CHECK(got && got->revive && got->used);
        r[l.buttons] = 0x48;  // circle is not it
        got = pd::sony_report(l.pad, r);
        CHECK(got && !got->revive && got->used);
        r[l.buttons] = 0x08;
        r[l.buttons + 1] = 0xC0;  // both stick clicks are the game's Focus, no mark
        got = pd::sony_report(l.pad, r);
        CHECK(got && !got->mark && got->used);
        r[l.buttons + 1] = 0x10;  // Share / Create is
        got = pd::sony_report(l.pad, r);
        CHECK(got && got->mark && !got->revive);
        r[l.buttons + 1] = 0;
        r[l.sticks] = 255;
        got = pd::sony_report(l.pad, r);
        CHECK(got && !got->revive && got->used);
        CHECK(!pd::sony_report(l.pad, std::span(r).first(l.buttons + 1)));  // cut short
    }
    const std::vector<uint8_t> sound = {0x11, 0x40, 0, 128, 128, 128, 128, 0x28, 0, 0};
    CHECK(!pd::sony_report(pd::Sony::DualShock4, sound));
    CHECK(!pd::sony_report(pd::Sony::DualSense, {}));

    using D = pd::Device;
    CHECK(pd::last_used(D::Keyboard, false, true, true) == D::PlayStation);  // Steam Input: both at once
    CHECK(pd::last_used(D::Keyboard, true, true, false) == D::Xbox);
    CHECK(pd::last_used(D::Xbox, true, false, false) == D::Keyboard);
    CHECK(pd::last_used(D::PlayStation, false, false, false) == D::PlayStation);
}
