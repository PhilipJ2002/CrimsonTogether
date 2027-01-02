namespace journal_test {
using namespace gift_journal;
constexpr uint64_t kT = 1'000'000'000'000;  // some FILETIME

Record rec(Step s, uint64_t id, uint64_t at, bool item = false) {
    return {s, id, at, item ? item_offer::plain_item(static_cast<uint32_t>(id), 1) : Bytes{}};
}

void records() {
    Bytes file;
    const auto add = [&](const Record& r) {
        const Bytes b = encode(r);
        file.insert(file.end(), b.begin(), b.end());
    };
    CHECK(encode(rec(Step::Removed, 1, 5)).size() == kHead && encode(rec(Step::Held, 1, 5, true)).size() == kRecordMax);
    add(rec(Step::Removing, 7, kT, true));
    add(rec(Step::Held, 8, kT, true));
    add(rec(Step::Removed, 7, kT + 1));
    const size_t three = file.size();
    add(rec(Step::Made, 8, kT + 2));
    size_t good = 0;
    Entries e = replay(file, good);
    CHECK(good == file.size() && e.size() == 2);
    CHECK(e[7].step == Step::Removed && e[7].at == kT + 1 && e[7].item == item_offer::plain_item(7, 1));
    CHECK(e[8].step == Step::Made && e[8].item == item_offer::plain_item(8, 1));
    for (size_t n = three; n < file.size(); ++n) {  // the last one cut anywhere
        e = replay(Span(file).first(n), good);
        CHECK(good == three && e[8].step == Step::Held);
    }
    Bytes bad = file;
    bad[three + 6] ^= 1;  // its id
    replay(bad, good);
    CHECK(good == three);
    // Over is over: the other player saying it again opens nothing.
    add(rec(Step::Done, 8, kT + 3));
    add(rec(Step::Held, 8, kT + 4, true));
    e = replay(file, good);
    CHECK(good == file.size() && e[8].step == Step::Done && e[8].item.empty());
}

// What a start makes of each step, by the age of the newest save.
void restarting() {
    const auto after = [](Step s, uint64_t newest_save) {
        Entries e;
        note(e, rec(s, 1, kT, true));
        for (const Record& r : recover(e, newest_save, kT + 999)) note(e, r);
        return e[1].step;
    };
    const uint64_t older = kT - 1, same = kT, unsure = kT + kSaveMargin, newer = kT + kSaveMargin + 1;
    for (const uint64_t save : {older, same, unsure, newer}) {
        CHECK(after(Step::Removing, save) == Step::Done);
        CHECK(after(Step::Granted, save) == Step::Granted);  // told: never taken back
        CHECK(after(Step::Held, save) == Step::Held);
        CHECK(after(Step::Done, save) == Step::Done);
    }
    // Ours to give: only a save that surely no longer holds it lets the gift go on.
    CHECK(after(Step::Removed, older) == Step::Done && after(Step::Removed, unsure) == Step::Done);
    CHECK(after(Step::Removed, newer) == Step::Removed && saved_since(newer, kT) && !saved_since(unsure, kT));
    // Ours to make: again only when no save can hold it.
    for (const Step s : {Step::Making, Step::Made}) {
        CHECK(after(s, older) == Step::Held && after(s, same) == Step::Held);
        CHECK(after(s, kT + 1) == Step::Done && after(s, newer) == Step::Done);
    }
    for (const Step s : {Step::Removing, Step::Removed, Step::Making}) CHECK(after(s, 0) == s);  // saves unreadable
}

void on_disk() {
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / ("CrimsonTogether_journal_" + std::to_string(GetCurrentProcessId()) + ".bin");
    fs::remove(file);
    auto e = load(file);
    CHECK(e && e->empty() && !fs::exists(file));
    CHECK(append(file, rec(Step::Held, 3, kT, true)) && append(file, rec(Step::Making, 3, kT + 1)));
    const auto whole = fs::file_size(file);
    CHECK(whole == kRecordMax + kHead);
    // A write cut short is cut off, so that the next record can be read after it.
    std::ofstream(file, std::ios::binary | std::ios::app) << "half";
    e = load(file);
    CHECK(e && (*e)[3].step == Step::Making && fs::file_size(file) == whole);
    CHECK(append(file, rec(Step::Made, 3, kT + 2)));
    e = load(file);
    CHECK(e && (*e)[3].step == Step::Made && (*e)[3].item.size() == item_offer::kItemSize);
    const Bytes held = encode(rec(Step::Held, 4, kT, true));
    const auto add_raw = [&](Span b) {
        std::ofstream(file, std::ios::binary | std::ios::app)
            .write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    };
    const auto before = fs::file_size(file);
    add_raw(Span(held).first(kRecordMax - 1));  // all but one byte of a record with an item
    CHECK(load(file) && fs::file_size(file) == before);
    // More than that unreadable: hands off.
    std::ofstream(file, std::ios::binary | std::ios::app) << std::string(kRecordMax + 1, 'x');
    const auto size = fs::file_size(file);
    CHECK(!load(file) && fs::file_size(file) == size);
    // A whole record that does not read is damage, also near the end: cutting there would open a finished gift again.
    for (const size_t at : {size_t{5}, size_t{6}}) {  // its "has an item" byte; its id
        for (const bool last : {false, true}) {
            fs::remove(file);
            Bytes making = encode(rec(Step::Making, 4, kT + 1));
            making[at] ^= 1;
            add_raw(held);
            add_raw(making);
            if (!last) add_raw(encode(rec(Step::Done, 4, kT + 2)));
            const auto damaged = fs::file_size(file);
            CHECK(!load(file) && fs::file_size(file) == damaged);
        }
    }
    fs::remove(file);
    CHECK(!append(file / "no" / "such", rec(Step::Held, 3, kT)));
}

// The walk to an item in a server inventory, on a copy of the game's layout in our own memory.
void inventory() {
    std::vector<uint8_t> kinds(0x80), buckets(4 * 0x100), first(8), second(8), inv(0x28), bag(0x18), items(3 * 0xC8);
    const auto set = [](std::vector<uint8_t>& b, size_t at, auto v) { std::memcpy(b.data() + at, &v, sizeof v); };
    const auto addr = [](const auto& b) { return reinterpret_cast<uintptr_t>(b.data()); };
    std::vector<uintptr_t> records{addr(first), addr(second)}, bags{addr(bag)};
    set(kinds, 0x58, uint32_t{4}), set(kinds, 0x68, addr(buckets)), set(kinds, 0x70, addr(records));
    set(first, 4, uint16_t{6}), set(first, 6, uint16_t{11});
    set(second, 4, uint16_t{2}), set(second, 6, uint16_t{7});
    const size_t at = 2 * 0x100;  // keys 2 and 6 share a bucket
    set(buckets, at, uint32_t{2});
    set(buckets, at + 8, uint32_t{6}), set(buckets, at + 12, uint32_t{0});
    set(buckets, at + 16, uint32_t{2}), set(buckets, at + 20, uint32_t{1});
    CHECK(game::bag_number(addr(kinds), 2) == 7 && game::bag_number(addr(kinds), 6) == 11);
    CHECK(!game::bag_number(addr(kinds), 10) && !game::bag_number(addr(kinds), 3) && !game::bag_number(0, 2));

    set(inv, 0x18, addr(bags)), set(inv, 0x20, uint32_t{1});
    set(bag, 0, addr(items)), set(bag, 8, uint16_t{3}), set(bag, 0x10, uint16_t{7});
    CHECK(game::item_at(addr(inv), 7, 0) == addr(items) && game::item_at(addr(inv), 7, 2) == addr(items) + 2 * 0xC8);
    CHECK(!game::item_at(addr(inv), 7, 3) && !game::item_at(addr(inv), 11, 0) && !game::item_at(0, 7, 0));
}

}  // namespace journal_test

void test_gift_journal() {
    journal_test::records();
    journal_test::restarting();
    journal_test::on_disk();
    journal_test::inventory();
}
