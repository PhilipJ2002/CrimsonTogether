#pragma once
// [coop] share_mouth: while their voice line sounds from the speaker's spot (subtitle_share.h), whoever stands there
// here moves the mouth, with the speaker's own talking face clip (not in step with the words). The game's side:
// offsets.h, kLineUpdate. Never run in the game yet: the log tells.

#include <cstdint>

#include "common/protocol.h"  // Vec3

namespace cdmp::net {

// Once, at start; nothing moves when a function of the game's is not recognised.
void mouth_install();
// Their line is about to be posted, spoken at `spot`: the number to give mouth_sound_ended when its sound is over,
// 0 when nobody there can move a mouth. The game's sound update only.
uint32_t mouth_ask(const proto::Vec3& spot);
// Any thread.
void mouth_sound_ended(uint32_t line);

}  // namespace cdmp::net
