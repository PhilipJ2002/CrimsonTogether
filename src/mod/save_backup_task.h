#pragma once
// [coop] save_backup=1 or share_story=1: copies %LOCALAPPDATA%\Pearl Abyss\CD\save into
// ...\CD\save_crimson_together_backups\<yyyymmdd-hhmmss>\ (newest 5 kept, and for good
// those from before sharing; common/save_backup.h) on a worker thread of its own, so
// neither the game nor the network thread waits for the copy. The result goes to CrimsonTogether.log.

namespace cdmp {

// Once per game session; later calls do nothing. Returns at once. sharing: [coop] share_story is
// on, so a copy may be one that stays for good (left out: on, the safe side).
void save_backup_start_once(bool sharing);

// Where that copy stands. Done: every file was copied and compared. Failed also covers "no save
// found": nothing was backed up.
enum class SaveBackupState { NotStarted, Running, Done, Failed };
SaveBackupState save_backup_state();

}  // namespace cdmp
