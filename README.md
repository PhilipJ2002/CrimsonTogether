# Crimson Together

Play **Crimson Desert** (PC, Steam) together with one friend. Each of you plays in your own save and
sees the other as a character in your world. You fight the same enemies, and if you both want it,
you share quests.

This is an unofficial, early test version, made for two friends and without support. Most of it has never been
tried in the real game yet. Expect bugs, and do not use it with a save you cannot lose.

## What you both need

- Crimson Desert on Steam, version **1.0.0.4090**, on Windows 10 or 11. With any other version the mod
  switches itself off and the game runs normally.
- The **same version of this mod**. Take it from the same release.
- **One network for your two PCs.** [Radmin VPN](https://www.radmin-vpn.com) is free and works well: you both install and
  open it, one of you creates a network there, the other one joins it. If you have Tailscale, Hamachi or
  ZeroTier already, that works too, and in the same home you need nothing.

## Install and meet

1. Download the zip from the newest release on this page, unpack it and open the launcher (`CrimsonTogether.exe`).
   It finds the game and puts the mod in when you start. Windows may warn about an unknown publisher,
   because the file is not signed.
2. One of you chooses **Host a game**, presses **Copy invite** and sends it to the other. The one who is less
   far in the story should host. Windows asks the host once whether Crimson Together may use the network: press
   **Allow**, and tick private **and** public if there are boxes.
3. The other one chooses **Join a friend** and pastes the whole message.
4. You are now both in the lobby. It shows whether your mod, game and settings fit together. Both
   press **I am ready**, then the host presses **Start together**.
5. Both load your save. You see each other once you are both in the world and near each other. If you
   are far apart, travel to the same place.

Always start the game from the launcher when you play together. Next time the same invite still works.
A plan for the first session: [docs/FIRST-EVENING.md](docs/FIRST-EVENING.md).

## Sharing quests

This is **off** until you both turn it on, each in your own launcher under **Co-op settings**. It is new:
**try it first on a save you can lose.**

- It changes your own save. The mod first copies both save folders, and shares nothing before that
  worked. In a brand-new game, save once, close the game and start it again.
- **Who hosts?** The one who is less far in the story.
- The host leads: quest steps the host does also count for the guest, not the other way round.
- Bosses are still not properly shared. With quest sharing on, a boss that no camp or schedule placed should
  stay each player's own, with no copy of the host's beside it. New, never tried in the game and **off**: when
  you both fight the same such boss of the same scene, what one of you takes off it comes off the other's too,
  and when one of you beats it the other's is finished. It can take a boss past a phase in which it cannot be
  hurt and stall the quest; to try it anyway, both put `share_bosses=1` under `[coop]` in `CrimsonTogether.user.ini`. A
  boss may still appear twice or be replaced by the host's, and the host's win can still move the guest's quest
  on, or leave it stuck. Both save before a boss; if a quest jumps or stalls, close the game and do not play on
  in that save. If the guest sees two, the host can press Ctrl+F7 to stop sending enemies, and again after the
  fight.
- Changes count from the next start out of the launcher.

## Getting an old save back

The mod copies your save folder the first time you two connect after each start of the game. It keeps the
newest five copies. Copies whose name starts with `before-sharing-` are never deleted: one is made when you
begin to share quests, for the first time or again, and when there is a new save slot.

1. Close the game.
2. Press Windows+R, paste `%LOCALAPPDATA%\Pearl Abyss\CD` and press Enter.
3. Rename the folder `save` to `save_broken`. Do not delete it.
4. Open `save_crimson_together_backups` and copy the newest folder from before the trouble began. The name is the date
   and time of the copy: `20261230-200001` is 30 December 2026, 20:00:01. Leave a folder that ends in
   `.partial` alone, it is not complete.
5. Go back to the `CD` folder, paste the copy there and rename it to `save`.
6. Start the game and check that it is the right one. If not, close the game and repeat the steps with
   another copy.

If sharing quests was the problem, turn it off before you play on. This was not tried with Steam Cloud
yet: if Steam asks which save to use, choose the one on this PC.

## Keys

| Key | What it does |
|---|---|
| F8 | Shows or hides the mod's panel |
| Hold Mouse 4 | Talk (voice chat; another key can be chosen in the launcher) |
| Hold E, or A / cross on a controller, next to your friend | Revives them |
| Ctrl+Backspace | Takes the item your friend threw away for you |
| Ctrl+1 to Ctrl+4 | Short messages |
| Ctrl+5 | Marks your spot on your friend's map |
| Ctrl+6 | Race to that mark |
| Ctrl+7, Ctrl+8, Ctrl+9 | Rock-paper-scissors, hunt, hide and seek |
| Ctrl+- and Ctrl+= | Duel, fishing |
| Ctrl+0 | Stops a game |
| Ctrl+F7 | Host only: turns the copies of your enemies (and people) in the friend's world **off**, and on again |
| Ctrl+F12, or on a controller the View button held for a second (Share on PS4, Create on PS5) | Writes a numbered mark in both players' logs, for when something odd happens |

To give an item, throw it away next to your friend.

**Marks.** One of you makes it, once: a short notice with its number shows on both screens. Both logs get the
same number and the maker's time of day, each followed by what that game saw at that moment (positions, the
copies of enemies and people, what is waiting, the last hit). The game gets the button too: its own View button
changes the camera distance, so your view may step once.

## Known gaps

- Only two players.
- Only **Kliff** can be shown. While your friend plays another character, you see a marker only.
- While one of you is in **another area** (a dungeon, a dream, a boss's own place), nothing of the world
  is shared until you meet again.
- While your friend rides, their character can freeze and reload.
- **Bosses** are not properly shared: each of you may fight your own, or the guest may see two or only the
  host's. With quest sharing on, save before a boss.
- **Ordinary people** (new, on, never tried in the game: back up your save first): the guest should see the host's
  villagers near the two of you, at most 32 at once (sitting and working poses may be missing). Greeting or talking
  to one should reach the guest's own villager behind it; one the guest's world has no match for can only be looked
  at (perhaps half). The guest's own villagers with no copy stay, so some people may appear twice. Shops and gifts
  on a copy will probably not work, and the guest cannot hurt them (a guard only while it fights). The switch is
  **Host's villagers** under **Co-op settings** in the launcher, and only the guest's counts. The update turns it on
  once, also where it was off; what you set after that is kept. If a quest gets stuck on a person, turn it off and
  start the game again from the launcher.
- **Pets** are off. To try the copy of your friend's pet (never tried in the game, back up your saves first), you
  both turn on **Your friend's pet** under **Co-op settings**.
- Equipment, and items that do not stack, cannot be given.
- After an update of the game the mod stays off until there is a new version of it.

## If something is wrong

- **No panel and no notices, but co-op works:** after a graphics crash the mod keeps its panel off. Delete
  `CrimsonTogether_overlay_off.txt` in the game's `bin64` folder and start again.
- **"No answer yet":** the host opens the lobby first. In Radmin VPN you both have to be in the same network
  and see each other as connected. On the host's PC the Windows firewall has to allow Crimson Together, private
  **and** public: open "Allow an app through Windows Firewall", press **Change settings** and tick both. If it is not
  in the list, press **Allow another app** and pick `%APPDATA%\CrimsonTogether\CrimsonTogetherRelay.exe`.
- **You still do not find each other:** you both need the same version, and the guest the newest invite.
  An old invite is only a code without an address: ask for a new one.
- **"Another mod's winmm.dll":** another mod uses the same loader file. Remove that mod first.
- **Play alone without the mod, or take it out:** **Turn off** or **Remove** in the launcher, under
  **This PC and help**.
- **Ask for help:** use **Make a diagnose zip** in the launcher and send it to the friend who gave you this
  mod.

## Privacy

What is sent, to whom and when: [PRIVACY.md](PRIVACY.md). You play from PC to PC, there is no game server. Only the
VPN you chose carries your encrypted game traffic.

## Building it yourself

You need Windows x64, Visual Studio 2022 (or its Build Tools) with "Desktop development with C++", and
the .NET SDK for the launcher. `.\scripts\build.ps1` builds the mod and runs its tests,
`.\scripts\package_release.ps1` makes the zip. The launcher carries the mod and the small program the two PCs meet at:
copy `CrimsonTogether.asi` and `CrimsonTogetherRelay.exe` from `build\bin\RelWithDebInfo` to `dist` before you build it. Read [CONTRIBUTING.md](CONTRIBUTING.md) before you change
anything.

## Credit and licence

Crimson Together is free software under the **GNU General Public License version 3** ([LICENSE](LICENSE)), with
**no warranty**. Whoever gets the mod also gets its source code: this repository. It is a modified version,
changed since 30 December 2026, of CDMP 0.5.102 (Copyright (C) 2026 BreakNeck LLC), which was made from Crimson
Desert Multiplayer (Copyright (C) 2026 ByJunter). What was changed, and by whom the rest was made:
[CREDITS.md](CREDITS.md). The licences of the parts it uses: [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).
(In the zip these files end in `.txt`.)

Crimson Desert and Pearl Abyss are trademarks of Pearl Abyss Corp. This mod is not affiliated with or
endorsed by Pearl Abyss and contains no game files. Steam is a trademark of Valve Corporation.
