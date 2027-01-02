#pragma once
// [coop] share_subtitles (common/subtitle.h): hears our own game write a subtitle, and takes the other player's.
// The game's function and layouts: offsets.h, kShowSubtitle. Never run in the game yet: the log tells.
// [coop] share_voice (common/voice_line.h): the same lines' voice; offsets.h, kPlayLineVoice.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cdmp::net {

// Once; false when the function is not recognised. Without it nothing is sent and nothing of theirs is shown.
bool subtitles_install();

// Network thread: a line our own game wrote, for RelKind::Subtitle. One older than a few seconds is left out.
std::optional<std::vector<uint8_t>> subtitles_take_outgoing();
// Network thread: theirs, as the text to show, or nothing (not_here, off, not one, or our own game wrote the same).
// not_here: why their talk is not ours to read now, "" when it is. The log says what became of each line.
std::optional<std::string> subtitles_on_message(const std::vector<uint8_t>& bytes, uint32_t now_ms,
                                                const std::string& not_here);

// At start, only with this player's own [coop] share_voice=1: the hooks. Both players need it.
void voice_listen();
// Network thread: our wish and our lines, for RelKind::LineVoice.
std::optional<std::vector<uint8_t>> voice_take_outgoing(uint32_t now_ms);
// Network thread: their wish (our lines are told from then on) or their line (played here unless not_here says why
// not, or our own game spoke it). Neither does anything with our own switch off. The line is posted by the game's
// sound update, after it has loaded the event's sound bank the way it does for its own sounds.
void voice_on_message(const std::vector<uint8_t>& bytes, uint32_t now_ms, const std::string& not_here);

}  // namespace cdmp::net
