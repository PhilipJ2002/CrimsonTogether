#pragma once
// The logic behind the guards at off::kLayerRecordPick, off::kLayerRecordSite and off::kLayerTailSite.
#include <excpt.h>

#include <cstdint>

#include "mod/game/offsets.h"

namespace cdmp::game {

// True when layer 0 of this character-control component is missing, has no current action or no playback:
// the code after the site reads all three with no check. An unreadable component is left to the game.
inline bool layer0_plays_nothing(uintptr_t control) {
    namespace off = build_4090;
    __try {
        const auto layer = *reinterpret_cast<const uintptr_t*>(control + off::kControl_Layer0);
        return !layer || !*reinterpret_cast<const uintptr_t*>(layer + off::kLayer_Current) ||
               !*reinterpret_cast<const uintptr_t*>(layer + off::kLayer_Playback);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Takes back the layer update's new-action flag for one layer (off::kLayerFlagsRead); `frame` is the
// update's rsp. An unreadable frame or array is left alone.
inline void drop_new_action_flag(uintptr_t frame, uintptr_t layer) {
    __try {
        auto* const flags = *reinterpret_cast<uint8_t* const*>(frame + build_4090::kLayerFlagsSlot);
        flags[layer] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// off::kLayerRecordPick: true when no record was picked for this layer. Its new-action flag is then taken back and
// `current` gets what the loop keeps in r13; the caller goes on with the next layer. An unreadable frame or array is
// left to the game.
inline bool leave_layer_as_it_is(uintptr_t frame, uintptr_t layer, uintptr_t& current) {
    __try {
        if (*reinterpret_cast<const uintptr_t*>(frame + 0x48) != 0) return false;
        const uint8_t now = *reinterpret_cast<const uint8_t*>(frame + build_4090::kLayerCurrentSlot);
        (*reinterpret_cast<uint8_t* const*>(frame + build_4090::kLayerFlagsSlot))[layer] = 0;
        current = now;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace cdmp::game
