#pragma once
// [coop] other_characters, the sending side: the loads of the characters we have played, kept by player key, so that
// switching back to one sends it again. Whether the game sends a new load on a switch was never seen. Here so the
// unit tests reach it.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>

#include "common/keys.h"

namespace cdmp {

// A StartAction names its actor first.
inline bool action_of(const std::vector<uint8_t>& action, uint32_t key) {
    uint32_t actor = 0;
    if (action.size() < sizeof actor) return false;
    std::memcpy(&actor, action.data(), sizeof actor);
    return actor == key;
}

// shortcut: kept for the whole session, so after loading another save a switch back could send that character as the
// save before had it (a new load of the key replaces it); drop them on a save load once a log shows how to tell one.
template <class Load>
class OtherCharacters {
public:
    static constexpr size_t kKept = 4;
    static constexpr int kLooks = 3;  // one look a second: a new load can be ahead of the controlled actor

    void keep(uint32_t key, Load load) {
        std::erase_if(kept_, [key](const auto& e) { return e.first == key; });
        kept_.emplace_back(key, std::move(load));
        if (kept_.size() > kKept) kept_.erase(kept_.begin());  // the oldest
    }

    // One look at the controlled actor (0 = not in the world). `current` is the player whose load we hold. Gives the
    // kept load to change to once the actor has stayed another player of ours for kLooks looks; a mount or any
    // other actor changes nothing.
    std::optional<std::pair<uint32_t, Load>> follow(uint32_t controlled, uint32_t current) {
        if (!current || controlled == current || !net::keys::is_class(controlled, net::keys::kClassPlayer)) {
            looks_ = 0;
            return std::nullopt;
        }
        if (controlled != seen_) seen_ = controlled, looks_ = 0;
        if (looks_ < kLooks) ++looks_;
        if (looks_ < kLooks) return std::nullopt;
        for (auto it = kept_.begin(); it != kept_.end(); ++it) {
            if (it->first != controlled) continue;
            auto out = std::move(*it);
            kept_.erase(it);
            looks_ = 0;
            return out;
        }
        return std::nullopt;
    }

private:
    std::vector<std::pair<uint32_t, Load>> kept_;  // oldest first
    uint32_t seen_ = 0;
    int looks_ = 0;
};

}  // namespace cdmp
