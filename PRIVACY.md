# Privacy: what Crimson Together sends, to whom and when

This is the complete list for the mod (`CrimsonTogether.asi`) and its launcher. There are no accounts, no ads and no
statistics. Nothing is downloaded, and nothing is reported to a website. The people who made this
version receive nothing, except what you send them yourself.

## Always, when you play together

**To your friend**

- From the launcher, while the lobby is open: your player name, the versions of your launcher, mod and game
  and a check number of the mod file, your ping, your co-op choices (sharing quests, enemy toughness, voice
  chat), whether you are ready and whether your game runs.
- From the game, while you are connected: your player name and mod version; your character (looks, gear,
  movement, position and area, health, buffs, death); your blows on enemies and the blows on you; short
  messages, marks, games and items you give; whether you want to share quests and whether your save was
  copied.
- When you host, also the time of day, the weather and the enemies near you. While you both share quests and
  boss fights, also your quest steps and boss fights.
- **Your voice**, but only while you hold the talk key (Mouse 4 at first) and are connected. To switch it off:
  "Voice chat" under "Co-op settings" in the launcher, or `enabled=0` under `[voice]` in `CrimsonTogether.ini`.

**Through whom it travels**

- **With a code (the launcher's way):** through a relay server (`66.51.99.113`, UDP port 37020). **This server does
  not belong to the makers of this version**, but to those of the mod this one was made from (CREDITS). It
  passes your traffic on, and it sees the IP address and port of both of you, when you are connected and how
  much is sent. The lobby, the game and your voice are encrypted with a key made from the code, and the relay
  does not get the code. By its source code (`tools/relay`) it keeps what it sees in memory, and its log gets
  one line with the time and the IP address when somebody enters a room, unless it was started with `--quiet`.
  How its owner runs it is not known here. Your friend does not see your IP address.
- The launcher also sends the relay a few small test packets to measure your connection. They contain nothing
  about you, but the relay sees your IP address.
- **With `transport=steam` (without the launcher):** through Steam's own relay servers. Your friend then sees
  your Steam name and Steam ID.

## To Discord, on your own PC (on at first)

While the launcher is open and you are in a lobby or in the game, it tells the Discord program on the same PC:
the state ("Waiting in the lobby", "In the lobby", "Playing together" or "Playing alone"), "2 of 2" when you
are together, when you started, the name of the picture to show, and the number Windows gave the launcher's
process. Discord shows this to the people who can see your status. Your friend's name and the code are never
in it. To switch it off: "Show on Discord" in the launcher.

## What stays on your PC

The mod and the launcher never send these files.

- In the game's `bin64` folder: `CrimsonTogether.ini`, `CrimsonTogether.log` and the logs of the last five sessions, and small files the
  mod keeps for itself. With `record=1` under `[sniffer]` also recordings of the game's internal messages.
- In `%APPDATA%\CrimsonTogether\launcher.json`: your name, your friend's name, the codes and your choices.
- In `%LOCALAPPDATA%\Pearl Abyss\CD\save_crimson_together_backups`: copies of your saves.
- "Make a diagnose zip" puts a zip on your Desktop. Names, Steam IDs, IP addresses and codes in it are replaced.
  It goes nowhere unless you send it.

The mod does not touch your Steam account and reads no passwords or payment data. Not part of the mod: the game
itself reports its own crashes to Pearl Abyss, and Steam and Discord have their own privacy policies.
