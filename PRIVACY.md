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
- The subtitles your game shows, as text, so your friend can read a conversation you have. To switch it off:
  `share_subtitles=0` under `[coop]` in `CrimsonTogether.user.ini` (without the launcher: in `CrimsonTogether.ini`).
- Only if you and your friend both set `share_voice=1`: which voice lines your game speaks in a conversation (the number of
  the game's sound, its file name and where the person speaking stands, no audio), so their game can play the same
  ones from there.
- When you host, also the time of day, the weather and the enemies near you, and, unless your friend switched
  "Host's villagers" off, the ordinary people near the two of you. With "Your friend's pet" on, also your pet. While you both share quests and
  boss fights, also your quest steps and boss fights.
- **Your voice**, but only while you hold the talk key (Mouse 4 at first) and are connected. To switch it off:
  "Voice chat" under "Co-op settings" in the launcher, or `enabled=0` under `[voice]` in `CrimsonTogether.ini`.

**Through whom it travels**

- **With an invite (the launcher's way): from PC to PC, through a network that only you share.** There is no game
  server, neither ours nor anybody else's. Mostly this network is **Radmin VPN**; Tailscale,
  Hamachi, ZeroTier or your home network work too.
- The makers of that VPN carry the traffic, and it can pass through their servers when your two PCs do not reach
  each other directly. They know your IP addresses, that your two PCs are in one network, when you are
  connected and how much is sent. What they do with that is in their own privacy policy. They cannot read it:
  the lobby, the game and your voice are encrypted with a key made from the code in the invite.
- The two of you meet at a small program on the host's PC (`CrimsonTogetherRelay.exe`, UDP port 37020; its source code is in
  `tools/relay`). The host's launcher starts it, and it ends with the lobby and the game. It writes no log. Other
  people in the same network could see that it runs, but not what you send.
- The invite contains the code and the address of the host's PC in that network (with Radmin VPN one that begins
  with 26). So send it only to your friend. The host's PC sees the friend's address in that network too.
- The friend's launcher also sends the host's PC a few small test packets to measure the way between you.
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
- In `%APPDATA%\CrimsonTogether`: `launcher.json` with your name, your friend's name, the codes, the addresses from the invites
  and your choices; on the host's PC also `CrimsonTogetherRelay.exe`.
- In `%LOCALAPPDATA%\Pearl Abyss\CD\save_crimson_together_backups`: copies of your saves.
- "Make a diagnose zip" puts a zip on your Desktop. Names, Steam IDs, IP addresses and codes in it are replaced.
  It goes nowhere unless you send it.

The launcher looks at the names and addresses of this PC's network adapters, to find the VPN, and at the list of rules
of the Windows firewall, to tell you when it blocks your friend. It changes neither of them.

The mod does not touch your Steam account and reads no passwords or payment data. Not part of the mod: the game
itself reports its own crashes to Pearl Abyss, and Steam and Discord have their own privacy policies.
