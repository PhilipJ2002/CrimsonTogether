#pragma once
// Giving an item: wire format and rules (item_gift.h uses it).
//
// The player throws an item away in the game's own inventory next to the
// friend; the friend is offered it and asks for it with a key. Only when the
// thrower's own server has said that nothing of it is left (not in the bag, not
// on the ground) is it granted, and only then does the friend's own server make
// it anew, from its kind and count. Each step happens at most once per offer:
// where an answer is missing the item may be lost, never doubled.
//
// Wire (RelKind::Item, reliable): u8 version | u8 type | u64 id, and for an
// Offer also u32 key | u32 count. Pure logic, unit-tested.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace cdmp::item_offer {

using Bytes = std::vector<uint8_t>;
using Span = std::span<const uint8_t>;

// The caller has checked the size.
template <class T>
T get(Span b, size_t at) {
    T v;
    std::memcpy(&v, b.data() + at, sizeof v);
    return v;
}
template <class T>
void put(Bytes& b, size_t at, T v) {
    std::memcpy(b.data() + at, &v, sizeof v);
}

inline constexpr uint32_t kOfferMs = 60000;  // how long the friend can take it

// ------------------------------------------------------------------ messages
inline constexpr uint8_t kVersion = 1;
enum class Type : uint8_t {
    Offer = 1,  // thrower: this lies here for you
    Take = 2,   // friend: I want it
    Grant = 3,  // thrower: it is gone from my game, make yours
    Gone = 4,   // thrower: no longer to be had
};
struct Msg {
    Type type{};
    uint64_t id = 0;
    uint32_t key = 0, count = 0;  // Offer only
    bool operator==(const Msg&) const = default;
};

inline Bytes encode(const Msg& m) {
    Bytes b(m.type == Type::Offer ? 18 : 10);
    b[0] = kVersion;
    b[1] = static_cast<uint8_t>(m.type);
    put(b, 2, m.id);
    if (m.type == Type::Offer) put(b, 10, m.key), put(b, 14, m.count);
    return b;
}
inline std::optional<Msg> decode(Span b) {
    if (b.size() < 10 || b[0] != kVersion || b[1] < 1 || b[1] > 4) return std::nullopt;
    Msg m;
    m.type = static_cast<Type>(b[1]);
    m.id = get<uint64_t>(b, 2);
    if (b.size() != (m.type == Type::Offer ? 18u : 10u)) return std::nullopt;
    if (m.type != Type::Offer) return m;
    m.key = get<uint32_t>(b, 10), m.count = get<uint32_t>(b, 14);
    if (!m.key || !m.count) return std::nullopt;
    return m;
}

// ------------------------------------------------------------------ the item
// What a player's own game data says about a kind of item (never the peer's word).
struct Facts {
    int64_t max_stack = 0;
    bool discardable = false, blocked = false, equipment = false, money = false;
    bool own_bag = false;  // it goes to a bag of its own (quest items, ships, ..), not to the ordinary one
    bool capped = false;   // one full stack is all a player can carry: more is dropped without a word
    // For gear (checked_item).
    bool use_immediately = false;
    uint16_t max_endurance = 0;
    uint32_t enchant_levels = 0, max_sockets = 0;
};
// nullptr: an ordinary item, for which kind and count are everything there is.
// Else why not, as the player reads it after "<item> can't be given: ".
inline const char* why_not(const std::optional<Facts>& f, uint16_t enchant, int64_t count) {
    if (!f) return "this game has no data for it";
    if (f->equipment || enchant) return "it would lose its upgrades";
    if (f->money) return "money stays with its owner";
    if (f->own_bag) return "quest and special items stay with their owner";
    if (!f->discardable || f->blocked) return "it is bound to its owner";
    if (f->max_stack <= 1) return "only items that stack can be given";
    if (count <= 0 || count > f->max_stack || count > UINT32_MAX) return "too many at once";
    return nullptr;
}

// An item's name out of the game's texts: up to its NUL, one line, and only what
// the overlay's font can draw (Latin-1 as UTF-8). "" = use the number instead.
inline std::string clean_name(Span raw) {
    std::string s;
    for (size_t i = 0; i < raw.size(); ++i) {
        const uint8_t c = raw[i];
        if (c == 0) return s;
        if ((c == 0xC2 || c == 0xC3) && i + 1 < raw.size() && raw[i + 1] >= (c == 0xC2 ? 0xA0 : 0x80) &&
            raw[i + 1] <= 0xBF) {
            s += static_cast<char>(c);
            s += static_cast<char>(raw[++i]);
        } else if (c >= 0x20 && c < 0x7F && c != '{' && c != '<') {  // { and < start the game's markup
            s += static_cast<char>(c);
        } else {
            return {};
        }
    }
    return {};
}

// --------------------------------------------- the game's messages (payloads)
// An item value as the game sends it; sizes and places are those of build 4090.
inline constexpr size_t kItemSize = 393;
struct Item {
    uint64_t no = 0;  // this very item or stack
    uint32_t key = 0;
    uint16_t enchant = 0;
    int64_t count = 0;
};
// The item values that fill a message from `head` to its end; any other size: none.
inline std::vector<Item> items_in(Span p, size_t head) {
    std::vector<Item> out;
    if (p.size() <= head || (p.size() - head) % kItemSize) return out;
    for (size_t at = head; at < p.size(); at += kItemSize) {
        const Item i{get<uint64_t>(p, at), get<uint32_t>(p, at + 8), get<uint16_t>(p, at + 0xC),
                     get<int64_t>(p, at + 0xE)};
        if (i.key && i.count > 0) out.push_back(i);
    }
    return out;
}
// The game's own empty item value with a kind and a count: the server numbers
// it, and everything an ordinary item does not have stays as the game leaves it.
inline Bytes plain_item(uint32_t key, int64_t count) {
    Bytes b(kItemSize);
    std::fill_n(b.begin(), 8, uint8_t{0xFF});
    put(b, 0x08, key);
    put(b, 0x0E, count);
    for (size_t i = 0; i < 5; ++i) b[0x40 + i * 7] = 0xFF;  // no sockets
    b[0x5E] = 0xFF;
    for (size_t i = 0; i < 12; ++i) {  // no dyes
        b[0x64 + i * 15] = 0xFF;
        std::fill_n(b.begin() + 0x69 + i * 15, 3, uint8_t{0xFF});
    }
    std::fill_n(b.begin() + 0x11C, 4, uint8_t{0xFF});
    for (size_t i = 0; i < 6; ++i) b[0x140 + i * 5] = 0x12;
    return b;
}

// Trace gifts: where `b` differs from `a` (same size), for the log: " +offset=b's bytes" in hex for each run.
inline std::string differences(Span a, Span b) {
    std::string s;
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
        if (a[i] == b[i]) continue;
        if (i == 0 || a[i - 1] == b[i - 1]) {
            s += " +";
            for (int shift = 8; shift >= 0; shift -= 4) s += kHex[(i >> shift) & 15];
            s += '=';
        }
        s += kHex[b[i] >> 4];
        s += kHex[b[i] & 15];
    }
    return s;
}

// ------------------------------------------------------------- message v2, gear
// For giving an item with all it holds. Nothing sends it yet: a log of a real
// session ([coop] gift_log) has to show what a weapon's value looks like first.
// u8 2 | u8 type | u64 id, and for an Offer and a Grant the whole item value.
inline constexpr uint8_t kVersion2 = 2;
enum class Type2 : uint8_t {
    Offer = 1,  // thrower: this is for you
    Take,       // friend: I want it
    Grant,      // thrower: a save of mine no longer holds it, make yours (as it was when it left)
    Held,       // friend: written down, it is mine to make
    Gone,       // thrower: no longer to be had
    Refuse,     // friend: I cannot take this
};
struct Msg2 {
    Type2 type{};
    uint64_t id = 0;
    Bytes item;  // Offer and Grant only
    bool operator==(const Msg2&) const = default;
};
inline bool carries_item(Type2 t) { return t == Type2::Offer || t == Type2::Grant; }

inline Bytes encode(const Msg2& m) {
    Bytes b(10);
    b[0] = kVersion2;
    b[1] = static_cast<uint8_t>(m.type);
    put(b, 2, m.id);
    if (carries_item(m.type)) b.insert(b.end(), m.item.begin(), m.item.end());
    return b;
}
// Only the shape; what the item holds is checked_item's to judge.
inline std::optional<Msg2> decode2(Span b) {
    if (b.size() < 10 || b[0] != kVersion2 || b[1] < 1 || b[1] > 6) return std::nullopt;
    Msg2 m;
    m.type = static_cast<Type2>(b[1]);
    m.id = get<uint64_t>(b, 2);
    if (b.size() != 10 + (carries_item(m.type) ? kItemSize : 0)) return std::nullopt;
    m.item.assign(b.begin() + 10, b.end());
    if (carries_item(m.type) && (!get<uint32_t>(m.item, 8) || get<int64_t>(m.item, 0xE) <= 0)) return std::nullopt;
    return m;
}

// Where two item values differ.
inline std::vector<uint16_t> differing_bytes(Span a, Span b) {
    std::vector<uint16_t> at;
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        if (a[i] != b[i]) at.push_back(static_cast<uint16_t>(i));
    }
    return at;
}
// Written for the bag an item is in, not part of what it is: its number, price,
// cooldown, slot, bag and new mark.
inline bool bag_field(size_t at) { return at < 8 || (at >= 0x16 && at < 0x28) || at == 0x5E || at == 0x5F || at == 0x181; }

struct Checked {
    Bytes item;                 // ready for our server; empty when refused
    const char* why = nullptr;  // as why_not's
};
// The item we would make of a value of theirs: the game's empty one, with only
// what our own table can check copied into it. If theirs holds anything else it
// is refused, so nothing of it is ever dropped. `f` is our table's word on its
// kind, `exists(key)` whether our table has a kind (gems, looks).
// shortcut: dyes, added stats, sharpness and the unnamed fields have no known
// limits, so an item that has any cannot be given; allow each once the play
// test's log shows what real gear holds. A socket's two bytes after the gem's
// kind are copied as sent: look at them in that log too before wiring this.
template <class Exists>
Checked checked_item(Span w, const std::optional<Facts>& f, Exists exists) {
    const auto no = [](const char* why) { return Checked{{}, why}; };
    if (w.size() != kItemSize || !get<uint32_t>(w, 8)) return no("it is not an item");
    if (!f) return no("this game has no data for it");
    if (f->money) return no("money stays with its owner");
    if (f->own_bag) return no("quest and special items stay with their owner");
    if (!f->discardable || f->blocked) return no("it is bound to its owner");
    if (f->use_immediately) return no("it is used the moment it is picked up");
    const int64_t count = get<int64_t>(w, 0xE);
    if (count <= 0 || count > f->max_stack || count > UINT32_MAX) return no("too many at once");

    const uint16_t enchant = get<uint16_t>(w, 0xC);
    if (enchant && (!f->equipment || enchant >= f->enchant_levels)) return no("this game does not allow its refinement");
    if (get<uint16_t>(w, 0x28) > f->max_endurance) return no("this game does not allow its wear");
    const size_t sockets = w[0x5D];  // 5 x {u32 gem kind, u16, u8} from 0x3A
    if (sockets > std::min<size_t>(f->max_sockets, 5) || (sockets && f->max_stack > 1)) {
        return no("this game does not allow its sockets");
    }
    for (size_t i = 0; i < sockets; ++i) {
        const uint32_t gem = get<uint32_t>(w, 0x3A + i * 7);
        if (gem && !exists(gem)) return no("this game does not know one of its gems");
    }
    const uint32_t look = get<uint32_t>(w, 0x114);  // its own kind unless its look was changed
    if (look && !exists(look)) return no("this game does not know its look");

    Bytes out = plain_item(get<uint32_t>(w, 8), count);
    const auto copy = [&](size_t at, size_t n) { std::copy_n(w.begin() + at, n, out.begin() + at); };
    copy(0x0C, 2), copy(0x28, 2), copy(0x3A, sockets * 7), copy(0x5D, 1), copy(0x114, 4);
    for (const uint16_t at : differing_bytes(out, w)) {
        if (!bag_field(at)) return no("it holds something that cannot cross yet");
    }
    return {std::move(out)};
}

inline constexpr size_t kDiscardReqSize = 234;
inline constexpr uint16_t kPopDestroyed = 0x2F, kPopToGround = 0x0A;  // why a thrown item left the bag
inline constexpr uint8_t kLoadObject = 7;     // ActorLoadDataAck: an object, not somebody
inline constexpr uint8_t kGoneAsked = 0x62;   // RemoveActorAck: because we asked for it

// What our player threw away: the game's own request, matched with everything its
// server says about it. One at a time; the next throw drops an unfinished one.
class ThrowWatch {
public:
    static constexpr uint32_t kAnswerMs = 3000;
    struct Thrown {
        uint32_t key = 0;  // 0: its kind was never seen
        uint16_t enchant = 0;
        int64_t count = 0;
        uint32_t object = 0;  // the actor on the ground; 0 = destroyed at once
        uint64_t no = 0;      // the number of the item or stack it left; 0: not confirmed
        const char* problem = nullptr;  // why nothing can be offered
    };

    // The removal names no kind, only the item's number: learnt from everything that brings items.
    void on_items(Span p, size_t head) {
        if (kinds_.size() > 100000) kinds_.clear();  // never in a normal game
        for (const Item& i : items_in(p, head)) kinds_[i.no] = {i.key, i.enchant};
    }
    void on_request(Span p, uint32_t now) {
        open_.reset();
        if (p.size() != kDiscardReqSize) return;
        open_.emplace();
        open_->bag = get<uint16_t>(p, 0), open_->slot = get<uint16_t>(p, 2), open_->count = get<int64_t>(p, 4);
        open_->at = now;
    }
    // RemoveItemToInventoryAck: u8 | u32 owner | u8 | u16 reason | 2 x u8 | n x {i64 count, u16 slot, u64 no, u16 bag}
    void on_removed(Span p, uint32_t own) {
        if (!open_ || open_->reason || p.size() < 30 || (p.size() - 10) % 20 || get<uint32_t>(p, 1) != own) return;
        for (size_t at = 10; at < p.size(); at += 20) {
            if (get<int64_t>(p, at) != open_->count || get<uint16_t>(p, at + 8) != open_->slot ||
                get<uint16_t>(p, at + 18) != open_->bag) {
                continue;
            }
            open_->no = get<uint64_t>(p, at + 10);
            open_->reason = get<uint16_t>(p, 6);
        }
    }
    void on_answer(Span p, uint32_t own, bool ok) {
        if (!open_ || p.size() < 4 || get<uint32_t>(p, 0) != own) return;
        if (ok) open_->answered = true;
        else open_.reset();  // nothing was thrown
    }
    // ActorLoadDataAck: records of u16 length | u8 type | u32 key | ...
    void on_load(Span p) {
        while (open_ && p.size() >= 19 && open_->loads.size() < 8) {
            const size_t n = size_t{2} + get<uint16_t>(p, 0);
            if (n < 19 || n > p.size()) return;
            if (p[2] == kLoadObject) open_->loads.emplace_back(p.begin(), p.begin() + n);
            p = p.subspan(n);
        }
    }
    std::optional<Thrown> take(uint32_t now) {
        if (!open_) return std::nullopt;
        const uint32_t age = now - open_->at;
        if (age > 2 * kAnswerMs) open_.reset();  // from before the link
        if (!open_ || (age <= kAnswerMs && !(open_->reason && open_->answered))) return std::nullopt;
        Thrown t;
        t.count = open_->count;
        t.no = open_->no;
        const auto kind = kinds_.find(open_->no);
        if (!open_->reason || !open_->answered) {
            t.problem = "our server did not confirm it";
        } else if (kind == kinds_.end()) {
            t.problem = "not known yet, pick it up and drop it again";
        } else {
            t.key = kind->second.key, t.enchant = kind->second.enchant;
            if (open_->reason == kPopToGround) {
                t.object = find_object(t.key);
                if (!t.object && age <= kAnswerMs) return std::nullopt;
                if (!t.object) t.problem = "it was not seen on the ground";
            } else if (open_->reason != kPopDestroyed) {
                t.problem = "it left the bag for another reason";
            }
        }
        open_.reset();
        return t;
    }

private:
    struct Kind {
        uint32_t key;
        uint16_t enchant;
    };
    struct Open {
        uint16_t bag = 0, slot = 0, reason = 0;
        int64_t count = 0;
        uint64_t no = 0;
        uint32_t at = 0;
        bool answered = false;
        std::vector<Bytes> loads;
    };
    // The object's load holds the item somewhere: its kind, then its count.
    uint32_t find_object(uint32_t key) const {
        for (const Bytes& l : open_->loads) {
            for (size_t at = 7; at + 12 <= l.size(); ++at) {
                if (get<uint32_t>(l, at) == key && get<int64_t>(l, at + 4) == open_->count) return get<uint32_t>(l, 3);
            }
        }
        return 0;
    }
    std::unordered_map<uint64_t, Kind> kinds_;
    std::optional<Open> open_;
};

// Trace gifts: what became of a thrown item whose kind is known. No object is not yet "destroyed".
inline const char* fate(const ThrowWatch::Thrown& t) {
    return t.object ? "it lies on the ground" : t.problem ? t.problem : "destroyed by the throw";
}

// ------------------------------------------------------------- the two sides
inline constexpr size_t kMaxOffers = 8, kMaxOut = 64;

// Lets `over` look at (and change) each offer once, and drops those it says are over.
template <class Offers, class Over>
void sweep(Offers& offers, Over over) {
    for (auto o = offers.begin(); o != offers.end();) {
        if (over(*o)) o = offers.erase(o);
        else ++o;
    }
}

// The thrower: what is on offer, and that it is gone from here before it is given.
class Giver {
public:
    static constexpr uint32_t kLiveMs = kOfferMs + 15000;  // a key pressed at the last moment still counts
    static constexpr uint32_t kRemoveMs = 6000, kResendMs = 4000;
    enum class What {
        Remove,     // ask our server to take `object` off the ground
        Taken,      // granted
        Withdrawn,  // picked up again, or no longer there
        Stuck,      // our server does not take things off the ground: none are offered again
        Expired,
    };
    struct Event {
        What what;
        uint32_t key, count, object;
        uint8_t reason;  // Withdrawn: the game's own for taking it away
    };

    // Ids start with a number of this run's own: an echo, or one of an earlier run, never matches.
    explicit Giver(uint32_t run) : run_(run) {}
    bool mine(uint64_t id) const { return id >> 32 == run_; }
    bool ground_works() const { return !stuck_; }

    bool offer(uint32_t key, uint32_t count, uint32_t object, uint32_t now) {
        if (offers_.size() >= kMaxOffers) return false;
        const uint64_t id = uint64_t{run_} << 32 | ++last_;
        offers_.push_back({id, key, count, object, now});
        out.push_back({Type::Offer, id, key, count});
        return true;
    }
    void on_take(uint64_t id) {
        const auto o = std::find_if(offers_.begin(), offers_.end(), [&](const Offer& x) { return x.id == id; });
        if (o != offers_.end() && !o->granted) o->wanted = true;
        else if (out.size() < kMaxOut) out.push_back({o != offers_.end() ? Type::Grant : Type::Gone, id});
    }
    // Our request to take it off the ground went out.
    void on_sent(uint32_t object) {
        for (Offer& o : offers_) o.sent |= o.asked && o.object == object;
    }
    void on_object_removed(uint32_t object, uint8_t reason) {
        for (Offer& o : offers_) {
            if (!object || o.object != object) continue;
            if (o.asked && reason == kGoneAsked) o.object = 0;
            else o.gone = true, o.reason = reason;
        }
    }
    std::vector<Event> tick(uint32_t now) {
        std::vector<Event> events;
        sweep(offers_, [&](Offer& o) {
            const auto tell = [&](What w) { events.push_back({w, o.key, o.count, o.object, o.reason}); };
            const auto end = [&](What w) {
                tell(w);
                out.push_back({Type::Gone, o.id});
                return true;
            };
            if (o.granted) return now - o.at > kLiveMs;
            if (o.gone) return end(What::Withdrawn);
            if (o.wanted && !o.object) {
                o.granted = true, o.at = now;  // the full time again: the link may lose the word
                out.push_back({Type::Grant, o.id});
                tell(What::Taken);
                return false;
            }
            const uint32_t since = now - o.asked_at;
            if (o.asked && o.sent && since > kRemoveMs) {
                stuck_ = true;
                return end(What::Stuck);
            }
            if (now - o.at > kLiveMs && !(o.asked && o.sent)) return end(What::Expired);
            // A menu holds our request back, then it is dropped: ask again. Twice does no harm.
            if (o.wanted && (!o.asked || (!o.sent && since > kResendMs))) {
                o.asked = true, o.asked_at = now;
                tell(What::Remove);
            }
            return false;
        });
        return events;
    }
    // The link is gone, the offers are not: a friend who comes back asks once more (Taker::reset). One who may
    // never have heard of an offer hears it again.
    void reset() {
        out.clear();
        for (const Offer& o : offers_) {
            if (!o.wanted && !o.granted && !o.gone) out.push_back({Type::Offer, o.id, o.key, o.count});
        }
    }

    std::deque<Msg> out;

private:
    struct Offer {
        uint64_t id;
        uint32_t key, count, object, at;
        uint32_t asked_at = 0;
        bool wanted = false, asked = false, sent = false, gone = false, granted = false;
        uint8_t reason = 0;
    };
    uint32_t run_, last_ = 0;
    bool stuck_ = false;
    std::vector<Offer> offers_;
};

// The friend: what they are offered, and one new item per grant.
class Taker {
public:
    static constexpr uint32_t kNoticeMs = 3000;  // a peer gets one line on our screen this often
    static constexpr uint32_t kSendMs = 5000, kAnswerMs = 15000, kAskedMs = 120000;
    enum class What {
        Show,      // tell the player about it; `detail`: the ms left
        Create,    // ask our server for it (then on_sent, on_added, on_refused)
        Got,       //
        Refused,   // our server said no (`detail`: its error; 0: they carry all they can): the key tries again
        NotSent,   // the request never went out: the key tries again
        NoAnswer,  // it may be there or not: never asked again. `detail` 1: silence, no more offers in this run
        Gone,      // `detail` 1: the player had read about it
        Expired,   // `detail` 1: it was already ours to make
    };
    struct Event {
        What what;
        uint32_t key, count, detail;
    };

    // Whether an offer is worth looking at: new, and not one of a flood (one said again after a reconnection is none).
    bool wants(uint64_t id, uint32_t now) {
        if (now - window_ > 10000) window_ = now, seen_ = 0;
        return !silent_ && std::find(known_.begin(), known_.end(), id) == known_.end() && ++seen_ <= kMaxOffers &&
               offers_.size() < kMaxOffers;
    }
    void add(const Msg& m, uint32_t now, bool capped = false) {
        known_.push_back(m.id);  // never again, whatever becomes of it
        if (known_.size() > 256) known_.pop_front();
        offers_.push_back({m.id, m.key, m.count, now, capped});
    }
    // The key: the offer the player has read about last.
    bool press() {
        Offer* o = nullptr;
        for (Offer& x : offers_) {
            if (x.line && waiting(x) && (!o || x.line > o->line)) o = &x;
        }
        if (!o) return false;
        if (o->state == State::Open) {
            o->state = State::Asked;
            out.push_back({Type::Take, o->id});
        }
        return o->due = true;
    }
    void on_grant(uint64_t id, uint32_t now) {
        for (Offer& o : offers_) {
            if (o.id != id || o.state != State::Asked) continue;
            o.state = State::Granted;
            o.at = now;  // it exists nowhere else now: the full time again to make room for it
        }
    }
    void on_gone(uint64_t id) {
        for (Offer& o : offers_) o.gone |= o.id == id && (o.state == State::Open || o.state == State::Asked);
    }
    // Our own request, seen on its way to our server: perhaps so late that it was given up on already.
    void on_sent(Span p) {
        if (p.size() != kItemSize) return;
        for (Offer& o : offers_) {
            if (!o.unseen || get<uint32_t>(p, 8) != o.key || get<int64_t>(p, 0xE) != o.count) continue;
            o.state = State::Creating, o.sent = true;
            o.unseen = o.got = false;  // what came before it was no answer to it
            return;
        }
    }
    // AddItemToInventoryAck (item values from +12, owner +1): the count may be the whole stack's.
    void on_added(Span p, uint32_t own) {
        if (p.size() < 12 || get<uint32_t>(p, 1) != own) return;
        for (const Item& i : items_in(p, 12)) {
            for (Offer& o : offers_) o.got |= o.state == State::Creating && i.key == o.key;
        }
    }
    void on_refused(uint32_t error) {
        if (Offer* o = creating()) o->refused = true, o->unseen = false, o->error = error;
    }
    std::vector<Event> tick(uint32_t now, bool can_create) {
        std::vector<Event> events;
        bool over = false;  // a line about an offer that is no more: the next one is due
        sweep(offers_, [&](Offer& o) {
            const auto tell = [&](What w, uint32_t detail = 0) {
                events.push_back({w, o.key, o.count, detail});
                const bool line = detail || (w != What::Create && w != What::Gone && w != What::Expired);
                if (line) told_ = now;
                over |= line && w != What::Refused && w != What::NotSent;
            };
            const uint32_t since = now - o.since;
            if (o.gone) {
                const bool asked = o.state == State::Asked, last_line = o.line && o.line == lines_;
                if (!asked && last_line && now - told_ < kNoticeMs) return false;  // time to read it
                tell(What::Gone, asked || last_line);
                return true;
            }
            if (o.state == State::Creating) {
                if (o.sent && o.got) {
                    tell(What::Got);
                    return true;
                }
                const bool late = since > (o.sent ? kAnswerMs : kSendMs);
                if (late && !o.refused && (o.sent ? !o.capped : o.got)) {
                    silent_ |= o.sent;
                    tell(What::NoAnswer, o.sent);
                    return true;
                }
                if (late || o.refused) {
                    tell(o.sent || o.refused ? What::Refused : What::NotSent, o.error);
                    o.state = State::Granted, o.due = false, o.line = ++lines_;
                }
                return false;
            }
            if (o.state == State::Granted && o.due) {
                if (!can_create || creating()) return false;  // an answer names no offer: one at a time
                o.state = State::Creating, o.since = now, o.unseen = true;
                o.sent = o.got = o.refused = false, o.error = 0;
                tell(What::Create);
                return false;
            }
            if (now - o.at <= (o.state == State::Asked ? kAskedMs : kOfferMs)) return false;
            if (o.state == State::Asked) tell(What::Gone, 1);  // no word from the other side
            else tell(What::Expired, o.state == State::Granted);
            return true;
        });
        if (over) tell_next();
        if (now - told_ >= kNoticeMs || !told_) {
            for (Offer& o : offers_) {
                if (!o.tell || !waiting(o) || o.gone) continue;
                o.tell = false, o.line = ++lines_;
                told_ = now;
                events.push_back({What::Show, o.key, o.count, kOfferMs - (now - o.at)});
                break;
            }
        }
        return events;
    }
    // Another line took the place of ours on the screen: what can be taken is told again after it.
    void covered(uint32_t now) {
        told_ = now;
        tell_next();
    }
    // The link is gone, and perhaps our question or its answer with it: ask again when it is back.
    void reset() {
        out.clear();
        for (const Offer& o : offers_) {
            if (o.state == State::Asked) out.push_back({Type::Take, o.id});
        }
    }

    std::deque<Msg> out;

private:
    enum class State { Open, Asked, Granted, Creating };
    struct Offer {
        uint64_t id;
        uint32_t key, count, at;
        bool capped = false;
        State state = State::Open;
        bool tell = true, gone = false;
        uint32_t line = 0;  // the last line that told the player to press the key for it (0: none yet)
        bool due = false;     // the player wants it and nothing has failed since
        bool unseen = false;  // the game was given our request, and it has not been seen going out
        bool sent = false, got = false, refused = false;
        uint32_t since = 0, error = 0;
    };
    // For the key.
    static bool waiting(const Offer& o) { return o.state == State::Open || (o.state == State::Granted && !o.due); }
    void tell_next() {
        const auto next = std::find_if(offers_.rbegin(), offers_.rend(),
                                       [](const Offer& o) { return waiting(o) && !o.gone; });
        if (next != offers_.rend()) next->tell = true;
    }
    Offer* creating() {
        const auto o = std::find_if(offers_.begin(), offers_.end(),
                                    [](const Offer& x) { return x.state == State::Creating; });
        return o == offers_.end() ? nullptr : &*o;
    }
    std::vector<Offer> offers_;
    std::deque<uint64_t> known_;
    uint32_t window_ = 0, seen_ = 0, told_ = 0, lines_ = 0;
    bool silent_ = false;
};

}  // namespace cdmp::item_offer
