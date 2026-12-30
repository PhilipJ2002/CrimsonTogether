#pragma once
// Whether quests and boss fights are shared right now (both players ticked the
// box and both saves are backed up: common/share_gate.h), and which side we
// are: the host's quests and bosses count for the guest too. Only CoopLink
// writes it; any thread reads it.
//
// The role goes off before the modules are reset. A reader on another thread
// that keeps something for later reads the role under the lock its reset takes:
// then nothing of an ended connection is left for the next one.

#include <atomic>

namespace cdmp::net {

enum class StoryRole { Off, Host, Guest };
inline std::atomic<StoryRole> g_story_role{StoryRole::Off};
inline StoryRole story_role() { return g_story_role.load(); }
inline bool story_shared() { return story_role() != StoryRole::Off; }

}  // namespace cdmp::net
