// Checks for the launcher's logic. No framework: each failure prints and the exit code is non-zero.
using Cdmp.Launcher;

// The player's own settings file is never read or written here.
var home = Path.Combine(Path.GetTempPath(), "CrimsonTogether_launcher_home_" + Guid.NewGuid().ToString("N"));
Settings.FilePath = Path.Combine(home, "launcher.json");
// Nor is Windows' firewall asked or made to ask: a relay of the tests is only there for this PC.
(OwnRelay.Port, OwnRelay.More, OwnRelay.FirewallRules) = (LobbyTests.FreePort(), "--loopback", () => []);
Game.Running = () => false;

if (args.Length >= 3 && args[0] == "--shots")
{
    int bad = Shots.Run(args[1..]);
    if (Directory.Exists(home)) Directory.Delete(home, true);
    return bad;
}

int failures = 0;
if (args.Length == 2 && args[0] == "--evening")
{
    // Only the two players' evening, with a picture of every step in the folder.
    ModelTests.OnWindowThread(async () =>
    {
        Shots.Prepare(message => Check(false, message));
        await WindowTests.EveningAsync(Check, Directory.CreateDirectory(args[1]).FullName);
    });
    if (Directory.Exists(home)) Directory.Delete(home, true);
    Console.WriteLine(failures == 0 ? "The evening went well" : $"{failures} failed");
    return failures;
}

void Check(bool ok, string what)
{
    if (ok) return;
    Console.WriteLine($"FAIL {what}");
    failures++;
}

// Room codes: the mod's format and the mod's typing rules (tests/relay_tests.inc).
var a = RoomCode.New();
var b = RoomCode.New();
Check(a.Length == 16 && a != b, "new codes are 16 chars and differ");
Check(a.All(c => "0123456789ABCDEFGHJKMNPQRSTVWXYZ".Contains(c)), "new code uses the Crockford alphabet");
Check(RoomCode.Format("01ABCDEFGHJKMNPQ") == "01AB-CDEF-GHJK-MNPQ", "format");
Check(RoomCode.Normalize("o1ab cdef-ghjk mnpq") == "01ABCDEFGHJKMNPQ", "normalize like the mod");
Check(RoomCode.Normalize("0IAB-CDEF-GHJK-MNPL") == "01ABCDEFGHJKMNP1", "I/L are 1");
Check(RoomCode.Normalize("ABCD-EFGH-JKMN") == null, "too short");
Check(RoomCode.Normalize("ABCD-EFGH-JKMN-PQRU") == null, "U is not a digit");
Check(RoomCode.Normalize(RoomCode.Format(a)) == a, "round trip");
Check(RoomCode.Find("Play with me, unquestionable 4K7Q-M2XP-9TBD-3RNW thanks") == "4K7QM2XP9TBD3RNW" && RoomCode.Find("the code: 4k7qm2xp9tbd3rnw.") == "4K7QM2XP9TBD3RNW", "a code somewhere in a text");
Check(RoomCode.Find("see you tonight") == null && RoomCode.Find("") == null, "no code in a text");
Check(RoomCode.Signs(" 4k7q-m2xp o!") == "4K7QM2XP0" && RoomCode.Format("4K7QM2") == "4K7Q-M2", "a code while it is typed");
Check(RoomCode.Find(" 01ab-cdef-ghjk-mnpq\r\n") == "01ABCDEFGHJKMNPQ" && RoomCode.Find("Join me: 01AB-CDEF-GHJK-MNPQ. See you") == "01ABCDEFGHJKMNPQ", "code found in a pasted text");
Check(RoomCode.Find("") == null && RoomCode.Find(null) == null && RoomCode.Find("no code in here-- at-all") == null
      && RoomCode.Find("X01AB-CDEF-GHJK-MNPQ") == null && RoomCode.Find(new string('A', 100_000)) == null, "no code where there is none");

// Ini edits keep comments and touch only the key in its section.
const string sample = "; top\r\n[net]\r\n; transport comment\r\ntransport=steam\r\nrole=host\r\n\r\n[steam]\r\npeer_steamid=\r\n";
var edited = Ini.Set(sample, "net", "transport", "relay");
Check(edited.Contains("transport=relay") && !edited.Contains("transport=steam") && edited.Contains("; transport comment"), "set existing key");
var added = Ini.Set(sample, "net", "send_rate_hz", "20");
Check(added.IndexOf("send_rate_hz=20") < added.IndexOf("[steam]"), "new key stays in its section");
var newSection = Ini.Set(sample, "relay", "room", "X");
Check(newSection.TrimEnd().EndsWith("[relay]\r\nroom=X"), "new section at the end");
Check(Ini.Set("[a]\r\n;x=1\r\n", "a", "x", "2").Contains("x=2") && Ini.Set("[a]\r\n;x=1\r\n", "a", "x", "2").Contains(";x=1"), "commented key is not edited");
Check(Ini.CleanName("Bad=Name;\nwith\ttabs and a very long tail that goes on") == "BadNamewithtabs and a ve", "name cleaned and cut to 24");
Check(Ini.CleanName("   ") == "Player", "empty name");

// The full ini from the real templates.
var host = Ini.Build(true, "Rowan", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ");
var guest = Ini.Build(false, "Friend", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ");
foreach (var (ini, role) in new[] { (host, "host"), (guest, "guest") })
{
    Check(ini.Contains("transport=relay") && !ini.Contains("transport=steam"), $"{role}: relay transport");
    Check(ini.Contains($"role={role}"), $"{role}: role");
    Check(ini.Contains("[relay]") && ini.Contains("server=1.2.3.4:37020") && ini.Contains("room=01AB-CDEF-GHJK-MNPQ"), $"{role}: relay section");
    Check(ini.Contains("[coop]") && ini.Contains("enabled=1"), $"{role}: template kept");
}
Check(host.Contains("player_name=Rowan") && host.Contains("enemy_relay=1"), "host template");
Check(guest.Contains("player_name=Friend") && guest.Contains("enemy_relay=0") && guest.Contains("time_sync=2"), "guest template");
foreach (var gone in new[] { "live_log", "public=", "public_name", "[update]" })
    Check(!host.Contains(gone) && !guest.Contains(gone), $"the ini has no {gone}: nothing reports, lists or updates any more");

// Install / remove in a stand-in game folder.
var dir = Path.Combine(Path.GetTempPath(), "CrimsonTogether_launcher_test_" + Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(Path.Combine(dir, "bin64"));
File.WriteAllText(Path.Combine(dir, "bin64", Game.Exe), "stand-in");
var bin = Game.BinFolder(dir)!;
Check(bin.EndsWith("bin64"), "bin64 found from the game root");
Check(Mod.State(bin) == ModState.NotInstalled, "starts not installed");
Mod.Install(bin);
Check(Mod.State(bin) == ModState.Installed, "installed");
Check(File.ReadAllBytes(Path.Combine(bin, "CrimsonTogether.asi")).SequenceEqual(Mod.Payload("payload.CrimsonTogether.asi")), "asi is the payload");
File.WriteAllText(Path.Combine(bin, "CrimsonTogether.asi"), "old build");
Check(Mod.State(bin) == ModState.Different, "another build is not ours");
Mod.Install(bin);
Check(Mod.State(bin) == ModState.Installed, "update");
File.WriteAllText(Path.Combine(bin, "CrimsonTogether.ini"), "keep me");
Mod.Remove(bin);
Check(!File.Exists(Path.Combine(bin, "CrimsonTogether.asi")) && !File.Exists(Path.Combine(bin, "winmm.dll")), "removed");
Check(File.ReadAllText(Path.Combine(bin, "CrimsonTogether.ini")) == "keep me", "ini kept on remove");
// Someone else's winmm.dll: never overwritten or deleted.
File.WriteAllText(Path.Combine(bin, "winmm.dll"), "another mod");
Check(Mod.State(bin) == ModState.ForeignLoader, "foreign loader detected");
bool threw = false;
try { Mod.Install(bin); } catch (InvalidOperationException) { threw = true; }
Check(threw && File.ReadAllText(Path.Combine(bin, "winmm.dll")) == "another mod", "foreign loader left alone on install");
Mod.Remove(bin);
Check(File.ReadAllText(Path.Combine(bin, "winmm.dll")) == "another mod", "foreign loader left alone on remove");
Directory.Delete(dir, true);

// Code signing is optional (AV/SmartScreen reputation only): updates are trusted through the
// ECDSA-signed update list, never the certificate. Say whether the embedded asi is signed; don't fail.
var payloadPath = Path.Combine(Path.GetTempPath(), "CrimsonTogether_payload_check.asi");
File.WriteAllBytes(payloadPath, Mod.Payload("payload.CrimsonTogether.asi"));
try
{
    var signed = System.Security.Cryptography.X509Certificates.X509Certificate.CreateFromSignedFile(payloadPath);
    Console.WriteLine($"note: embedded asi is code-signed ({signed.Subject})");
}
catch (System.Security.Cryptography.CryptographicException) { Console.WriteLine("note: embedded asi is NOT code-signed (allowed)"); }
File.Delete(payloadPath);

// Game build check: reads the PE TimeDateStamp of CrimsonDesert.exe.
var gdir = Path.Combine(Path.GetTempPath(), "CrimsonTogether_build_test_" + Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(gdir);
var gexe = Path.Combine(gdir, Game.Exe);
File.WriteAllBytes(gexe, ModelTests.FakePe(Game.SupportedPeTimestamp));
Check(Game.PeTimestamp(gexe) == Game.SupportedPeTimestamp, "reads the PE timestamp");
Check(Game.BuildProblem(gdir) == null, "supported build has no problem");
File.WriteAllBytes(gexe, ModelTests.FakePe(0x6B000000));
var problem = Game.BuildProblem(gdir);
Check(problem != null && problem.Contains("0x6B000000") && problem.Contains(Game.SupportedBuild) && problem.Contains("Let Steam update"),
      "an older build is reported with its stamp and the supported version, and Steam helps");
File.WriteAllBytes(gexe, ModelTests.FakePe(0x7B000000));
Check(Game.BuildProblem(gdir)?.Contains("new launcher file") == true, "a newer build needs a new launcher file");
File.WriteAllText(gexe, "stand-in");
Check(Game.PeTimestamp(gexe) == null && Game.BuildProblem(gdir) != null, "a non-PE exe is not taken as supported");
Check(Game.BuildProblem(gdir)!.Contains("Let Steam update"), "an exe that can't be read (Steam is at it) is no reason for a new launcher");
var truncated = ModelTests.FakePe(Game.SupportedPeTimestamp);
BitConverter.GetBytes(0x7FFFFFF0u).CopyTo(truncated, 0x3C);
File.WriteAllBytes(gexe, truncated);
Check(Game.PeTimestamp(gexe) == null, "e_lfanew past the end is rejected");
Directory.Delete(gdir, true);

// The launcher's supported build must be the one the mod's offsets are for.
string? offsets = null;
for (var d = new DirectoryInfo(AppContext.BaseDirectory); d != null && offsets == null; d = d.Parent)
    if (File.Exists(Path.Combine(d.FullName, "src", "mod", "game", "offsets.h"))) offsets = Path.Combine(d.FullName, "src", "mod", "game", "offsets.h");
if (offsets != null)
    Check(File.ReadAllText(offsets).Contains($"kPeTimestamp = 0x{Game.SupportedPeTimestamp:X8};"), "launcher build matches offsets.h kPeTimestamp");
else
    Check(false, "offsets.h found from " + AppContext.BaseDirectory);

Check(Mod.IsNewer(new Version(0, 4, 10), new Version(0, 4, 9)) && !Mod.IsNewer(new Version(0, 4, 9), new Version(0, 4, 10)), "versions compare as numbers");
Check(Mod.IsNewer(new Version(0, 0, 1), null) && !Mod.IsNewer(null, new Version(0, 0, 1)) && !Mod.IsNewer(null, null), "no version = oldest");
{
    // 0.6.10 (a player 12-09): a second, old CDMP in the game folder is switched off, other mods are not.
    var dupDir = Path.Combine(Path.GetTempPath(), "CrimsonTogether_dup_test_" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(dupDir);
    File.WriteAllBytes(Path.Combine(dupDir, "CrimsonTogether.asi"), System.Text.Encoding.ASCII.GetBytes("xx Crimson Desert Multiplayer xx"));
    File.WriteAllBytes(Path.Combine(dupDir, "CrimsonTogether.ini.asi"), System.Text.Encoding.ASCII.GetBytes("MZ .. Crimson Desert Multiplayer 0.4.3"));
    File.WriteAllBytes(Path.Combine(dupDir, "OtherMod.asi"), System.Text.Encoding.ASCII.GetBytes("MZ some other mod"));
    var dupOff = Mod.SwitchOffDuplicates(dupDir);
    Check(dupOff.Count == 1 && dupOff[0] == "CrimsonTogether.ini.asi", "the old second CDMP copy is switched off");
    Check(File.Exists(Path.Combine(dupDir, "CrimsonTogether.ini.asi" + Mod.DuplicateSuffix)) && !File.Exists(Path.Combine(dupDir, "CrimsonTogether.ini.asi")), "renamed to .duplicate-off");
    Check(File.Exists(Path.Combine(dupDir, "CrimsonTogether.asi")) && File.Exists(Path.Combine(dupDir, "OtherMod.asi")), "ours and other mods stay");
    Check(Mod.SwitchOffDuplicates(dupDir).Count == 0, "nothing left the second time");
    Directory.Delete(dupDir, true);
}
// Co-op settings (0.6.13): the mod's defaults, written into the ini a Start writes; CrimsonTogether.user.ini still wins.
{
    var st = new Settings();
    Check(st.Voice && st.VoiceKey == 0x05 && st.PartnerRevive && st.NoMenuPause && st.EnemyHpScale == "1.5" && st.HorseCopy, "co-op settings: defaults = the mod's");
    var built = CoopSettings.Apply("[coop]" + Environment.NewLine + "save_backup=1" + Environment.NewLine + "", st);
    Check(Ini.Get(built, "voice", "ptt_key") == "5" && Ini.Get(built, "coop", "enemy_hp_scale") == "1.5"
          && Ini.Get(built, "coop", "partner_revive") == "1" && Ini.Get(built, "coop", "save_backup") == "1"
          && Ini.Get(built, "coop", "horse") == "1", "co-op settings: written into the ini");
    st.Voice = false; st.EnemyHpScale = "2"; st.VoiceKey = 0x14; st.HorseCopy = false;
    built = CoopSettings.Apply(built, st);
    Check(Ini.Get(built, "voice", "enabled") == "0" && Ini.Get(built, "voice", "ptt_key") == "20" && Ini.Get(built, "coop", "enemy_hp_scale") == "2"
          && Ini.Get(built, "coop", "horse") == "0", "co-op settings: changed values replace the old ones");
    // Every launcher up to 0.6.0 wrote "HorseCopy": false, nobody's choice: the horse is on after an update, and stays off once switched off.
    Check(System.Text.Json.JsonSerializer.Deserialize<Settings>("""{"HorseCopy": false}""")!.HorseCopy
          && !System.Text.Json.JsonSerializer.Deserialize<Settings>(System.Text.Json.JsonSerializer.Serialize(st))!.HorseCopy,
          "co-op settings: the horse is on after an update, a choice made since is kept");
    var merged = Ini.Merge(built, null, "[coop]" + Environment.NewLine + "enemy_hp_scale=1" + Environment.NewLine + "");
    Check(Ini.Get(merged, "coop", "enemy_hp_scale") == "1", "co-op settings: CrimsonTogether.user.ini still overrides");
    Check(CoopSettings.VoiceKeys.Any(k => k.Vk == st.VoiceKey) && CoopSettings.Toughness.Any(t => t.Value == "1.5"), "co-op settings: offered choices");
}
{
    // [coop] share_story lets a friend's progress into the player's own save: on only while the player's box is ticked.
    Check(!new Settings().ShareStory && Ini.Get(host, "coop", "share_story") == "0" && Ini.Get(guest, "coop", "share_story") == "0",
          "share story: off by default, in both templates too");
    // The pet copy goes the same way. The templates leave the townsfolk off: only the box turns them on.
    Check(!new Settings().ShowPet && Ini.Get(guest, "coop", "suppress_people") == "0"
          && Ini.Get(host, "coop", "show_pet") == "0" && Ini.Get(guest, "coop", "show_pet") == "0", "pet: off by default, and both templates leave it and the villagers off");
    // Up to 0.7.0 the villagers box was off, and every settings file says so: on once after the update, a choice made since is kept.
    Check(new Settings().Villagers && System.Text.Json.JsonSerializer.Deserialize<Settings>("""{"Villagers": false}""")!.Villagers
          && !System.Text.Json.JsonSerializer.Deserialize<Settings>(System.Text.Json.JsonSerializer.Serialize(new Settings { Villagers = false }))!.Villagers,
          "villagers: on after the update, and stays off once switched off");
    // The 0.7 trials take no file and no click: on by default, and only their two switches decide.
    foreach (var on in new[] { true, false })
    {
        var trial = on ? new Settings() : new Settings { Voices = false, Trials = false };
        var stale = $"[coop]\r\nshare_voice={(on ? 0 : 1)}\r\nshow_bag={(on ? 0 : 1)}\r\n";
        var written = Ini.Merge(CoopSettings.Apply(Ini.Build(!on, "Rowan", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ"), trial), null, stale);
        foreach (var key in new[] { "share_voice", "ride_fix", "finish_push", "guest_hit_collision", "show_bag" })
            Check(Ini.Get(written, "coop", key) == (on ? "1" : "0") && Ini.Entries(written).Count(e => e.Key == key) == 1,
                  $"{key}: only the switch decides what a Start writes (on: {on})");
        Check(new[] { "gift_log", "share_bosses", "other_characters" }.All(k => Ini.Get(written, "coop", k) == "0"), "gift log, shared bosses and other characters stay off");
    }
    foreach (var on in new[] { true, false })
    {
        // The pet box the other way round than the villagers box: one never writes the other's key.
        var boxes = new Settings { Villagers = on, ShowPet = !on };
        boxes = System.Text.Json.JsonSerializer.Deserialize<Settings>(System.Text.Json.JsonSerializer.Serialize(boxes))!;
        var against = $"[coop]\r\nsuppress_people={(on ? 0 : 1)}\r\nshow_pet={(on ? 1 : 0)}\r\n";
        foreach (var asHost in new[] { true, false })
        {
            var start = CoopSettings.Apply(Ini.Build(asHost, "Rowan", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ"), boxes);
            foreach (var written in new[] { start, Ini.Merge(start, against, null), Ini.Merge(start, null, against) })
                foreach (var (key, ticked) in new[] { ("suppress_people", on), ("show_pet", !on) })
                    Check(Ini.Get(written, "coop", key) == (ticked ? "1" : "0") && Ini.Entries(written).Count(e => e.Key == key) == 1,
                          $"{key}: only the box decides what a Start writes (ticked: {ticked}, host: {asHost})");
        }

        // After an update: the settings read back from their file, a fresh template, and older files that say the opposite.
        var kept = System.Text.Json.JsonSerializer.Deserialize<Settings>(System.Text.Json.JsonSerializer.Serialize(new Settings { ShareStory = on }))!;
        Check(kept.ShareStory == on, $"share story: the settings remember it (on: {on})");
        var opposite = $"[coop]\r\nshare_story={(on ? 0 : 1)}\r\n";
        foreach (var asHost in new[] { true, false })
        {
            var ini = CoopSettings.Apply(Ini.Build(asHost, "Rowan", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ"), kept);
            foreach (var written in new[] { ini, Ini.Merge(ini, opposite, null), Ini.Merge(ini, null, opposite) })
                Check(Ini.Get(written, "coop", "share_story") == (on ? "1" : "0") && written.Split("share_story=").Length == 2,
                      $"share story: only the box decides what a Start writes (on: {on}, host: {asHost})");
        }
    }
    // The mouth box: experimental, off unless ticked, and CrimsonTogether.user.ini still wins over it.
    Check(!new Settings().Mouth && Ini.Get(host, "coop", "share_mouth") == "0" && Ini.Get(guest, "coop", "share_mouth") == "0",
          "share mouth: off by default, in both templates too");
    foreach (var on in new[] { true, false })
    {
        var start = CoopSettings.Apply(Ini.Build(!on, "Rowan", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ"), new Settings { Mouth = on });
        var mine = Ini.Merge(start, null, $"[coop]\r\nshare_mouth={(on ? 0 : 1)}\r\n");
        Check(Ini.Get(start, "coop", "share_mouth") == (on ? "1" : "0") && Ini.Get(mine, "coop", "share_mouth") == (on ? "0" : "1"),
              $"share mouth: the box decides, CrimsonTogether.user.ini still wins (ticked: {on})");
    }
    var before = System.Text.Json.JsonSerializer.Deserialize<Settings>("""{"Name": "Rowan", "Voice": false}""")!;
    Check(!before.ShareStory && !before.Voice, "share story: off in a settings file from before it, the other choices kept");
}
{
    // The asi's version resource; any other build, even one with a higher number, makes way for ours.
    Check(Mod.AsiVersion(ModelTests.FakeAsi(0, 4, 6, "x")) == new Version(0, 4, 6), "asi version read");
    Check(Mod.AsiVersion(System.Text.Encoding.ASCII.GetBytes("no resource here")) == null, "old asi has no version");
    var udir = Path.Combine(Path.GetTempPath(), "CrimsonTogether_update_test_" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(udir);
    File.WriteAllText(Path.Combine(udir, Game.Exe), "stand-in");
    Mod.Install(udir);
    foreach (var other in new[] { ModelTests.FakeAsi(99, 0, 0, "official and newer"), ModelTests.FakeAsi(0, 0, 1, "older") })
    {
        File.WriteAllBytes(Path.Combine(udir, "CrimsonTogether.asi"), other);
        Check(Mod.State(udir) == ModState.Different, "another build never counts as installed, whatever its version");
        Mod.Install(udir);
        Check(Mod.State(udir) == ModState.Installed, "ours takes its place");
    }
    File.WriteAllText(Path.Combine(udir, "CrimsonTogether.asi.old"), "left by the mod's updater");
    Mod.Remove(udir);
    Check(!File.Exists(Path.Combine(udir, "CrimsonTogether.asi")) && !File.Exists(Path.Combine(udir, "CrimsonTogether.asi.old")), "remove also takes the updater's leftovers");
    Directory.Delete(udir, true);
}
// "Save backups" opens the folder the mod writes (phase1-robust: save_crimson_together_backups next to the saves).
Check(Model.SaveBackupFolder.EndsWith(@"\Pearl Abyss\CD\save_crimson_together_backups"), "save backups folder is the mod's");

Check(Uri.TryCreate(Model.GuideUrl, UriKind.Absolute, out var u) && u.Scheme == "https", "the guide link is https");

{
    // Relay ping (RelayPing.cs): a guest Join for a random room, answered by a JoinAck (src/common/relay.h).
    var room = new byte[] { 1, 2, 3, 4, 5, 6, 7, 8 };
    var req = RelayPing.Request(room);
    Check(req.Length == 64 && req[0] == 'C' && req[1] == 'D' && req[2] == 'R' && req[3] == 1 && req[4] == 1
          && req.AsSpan(5, 8).SequenceEqual(room) && req[13] == 2 && req.Skip(14).All(x => x == 0), "ping is a padded guest Join");
    byte[] Ack(byte[] id) => [(byte)'C', (byte)'D', (byte)'R', 1, 0x81, .. id, 2, 0];
    Check(RelayPing.IsAnswer(Ack(room), room), "JoinAck for our room is the answer");
    Check(!RelayPing.IsAnswer(Ack([8, 7, 6, 5, 4, 3, 2, 1]), room) && !RelayPing.IsAnswer(Ack(room)[..14], room), "other room / short reply ignored");
    // A stand-in relay on loopback: first a reply for another room (ignored), then the real JoinAck.
    using var fake = new System.Net.Sockets.UdpClient(new System.Net.IPEndPoint(System.Net.IPAddress.Loopback, 0));
    var fakePort = ((System.Net.IPEndPoint)fake.Client.LocalEndPoint!).Port;
    int joins = 0;
    var server = Task.Run(async () =>
    {
        for (int i = 0; i < 3; i++)
        {
            var r = await fake.ReceiveAsync();
            if (r.Buffer.Length != 64 || r.Buffer[4] != 1 || r.Buffer[13] != 2) continue;
            joins++;
            await fake.SendAsync(Ack([9, 9, 9, 9, 9, 9, 9, 9]), r.RemoteEndPoint);
            await fake.SendAsync(Ack(r.Buffer[5..13]), r.RemoteEndPoint);
        }
    });
    var ms = RelayPing.MeasureAsync($"127.0.0.1:{fakePort}").GetAwaiter().GetResult();
    Check(ms is >= 0 and < 1500 && joins == 3, $"ping measured against a stand-in relay ({ms} ms, {joins} joins)");
    server.Wait(2000);
    // Nobody listening: no answer, quickly, never an exception.
    using var closed = new System.Net.Sockets.UdpClient(new System.Net.IPEndPoint(System.Net.IPAddress.Loopback, 0));
    var closedPort = ((System.Net.IPEndPoint)closed.Client.LocalEndPoint!).Port;
    closed.Close();
    Check(RelayPing.MeasureAsync($"127.0.0.1:{closedPort}", tries: 2, timeoutMs: 300).GetAwaiter().GetResult() == null, "no relay: no answer");
    Check(RelayPing.MeasureAsync("not an address").GetAwaiter().GetResult() == null, "bad address: no answer");
}

// ---------------- improve branch: vanilla mode, ini merge, anonymiser, diagnose zip, other mods, languages ----------------
{
    // Vanilla mode: off keeps the loader and CrimsonTogether.ini; on puts it back; Remove clears CrimsonTogether.asi.off too.
    var vdir = Path.Combine(Path.GetTempPath(), "CrimsonTogether_vanilla_test_" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(vdir);
    File.WriteAllText(Path.Combine(vdir, Game.Exe), "stand-in");
    Mod.Install(vdir);
    File.WriteAllText(Path.Combine(vdir, "CrimsonTogether.ini"), "mine");
    Mod.TurnOff(vdir);
    Check(Mod.State(vdir) == ModState.Off && File.Exists(Path.Combine(vdir, "CrimsonTogether.asi.off")) && !File.Exists(Path.Combine(vdir, "CrimsonTogether.asi"))
          && File.Exists(Path.Combine(vdir, "winmm.dll")) && File.ReadAllText(Path.Combine(vdir, "CrimsonTogether.ini")) == "mine", "vanilla: off keeps loader + ini");
    Mod.TurnOff(vdir);  // twice: no error
    Mod.Install(vdir);  // Start while off installs = on; the .off copy goes
    Check(Mod.State(vdir) == ModState.Installed && !File.Exists(Path.Combine(vdir, "CrimsonTogether.asi.off")), "vanilla: install while off turns it on");
    Mod.TurnOff(vdir);
    Mod.Remove(vdir);
    Check(!File.Exists(Path.Combine(vdir, "CrimsonTogether.asi.off")) && !File.Exists(Path.Combine(vdir, "winmm.dll")) && Mod.State(vdir) == ModState.NotInstalled,
          "vanilla: remove while off removes everything of ours");
    Directory.Delete(vdir, true);

    // Ini: Get / Entries, and a Start keeps the player's own choices.
    const string iniOld = "[net]\r\nrole=guest\r\nban_list=CrimsonTogether_bans.txt\r\n[overlay]\r\n;language=es\r\nlanguage=es\r\nenabled=0\r\n[coop]\r\nhorse=0\r\n";
    Check(Ini.Get(iniOld, "net", "ban_list") == "CrimsonTogether_bans.txt" && Ini.Get(iniOld, "overlay", "language") == "es" && Ini.Get(iniOld, "net", "nope") == null,
          "ini: Get reads values, skips comments");
    Check(Ini.Entries("[a]\r\nx=1\r\n;y=2\r\n[b]\r\nz = 3\r\n").SequenceEqual([("a", "x", "1"), ("b", "z", "3")]), "ini: Entries");
    var built = Ini.Build(true, "Rowan", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ");
    var merged = Ini.Merge(built, iniOld, null);
    Check(Ini.Get(merged, "net", "ban_list") == "CrimsonTogether_bans.txt" && Ini.Get(merged, "overlay", "enabled") == "0", "ini: ban list + overlay choices survive a Start");
    // The panel in the game speaks the launcher's language (it has English and Spanish), not that of the old file.
    foreach (var (lang, panel) in new[] { ("es", "es"), ("ko", "en"), ("en", "en") })
    {
        L.Use(lang);
        Check(Ini.Get(Ini.Merge(Ini.Build(true, "Rowan", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ"), iniOld, null), "overlay", "language") == panel, $"ini: panel language with the launcher in {lang}");
    }
    Check(Ini.Get(merged, "net", "role") == "host" && Ini.Get(merged, "coop", "horse") == Ini.Get(built, "coop", "horse"),
          "ini: launcher's role and the template's defaults (fixes) still win over the old file");
    var user = "[coop]\r\ndelay_ms=450\r\n[general]\r\nplayer_name=Hacker\r\n[relay]\r\nroom=XXXX\r\n";
    var withUser = Ini.Merge(built, null, user);
    Check(Ini.Get(withUser, "coop", "delay_ms") == "450", "ini: CrimsonTogether.user.ini overrides a setting");
    Check(Ini.Get(withUser, "general", "player_name") == "Rowan" && Ini.Get(withUser, "relay", "room") == "01AB-CDEF-GHJK-MNPQ",
          "ini: CrimsonTogether.user.ini can't override what the window decides");
    Check(Ini.Merge(built, null, null) == built, "ini: nothing to keep = unchanged");

    // Anonymiser: names, Steam ids, user + PC name, IPs; numbering stable across files; versions untouched.
    var an = new Anonymizer("rowana", "DESKTOP-TEST");
    an.AddName("Rowan");
    const string log1 = "[14:37:56] Config: player 'Rowan', peer 127.0.0.1:37015\r\n" +
                        "[14:38:14] Session: connected to peer 'Tester2'\r\n" +
                        "Mod file: C:\\Users\\rowana\\Games\\Crimson Desert\\bin64\\CrimsonTogether.asi on DESKTOP-TEST\r\n" +
                        "steam 76561198000000009 lobby 76561198000000001, peer 203.0.113.7:37015 relay 26.5.17.203:37020\r\n" +
                        "game 1.0.0.3850 launcher v1.2.3.4 mod 0.5.38 room=01AB-CDEF-GHJK-MNPQ\r\n" +
                        "Rowanfan is not Rowan\r\n";
    an.Learn(log1);
    var c1 = an.Clean(log1);
    var c2 = an.Clean("again: 'Tester2' from 203.0.113.7 steam 76561198000000009");
    Check(!c1.Contains("Rowan'") && c1.Contains("player '<player1>'") && c1.Contains("peer '<player2>'"), "anon: player names numbered");
    Check(c1.Contains("Rowanfan is not <player1>"), "anon: whole words only");
    Check(!c1.Contains("rowana") && c1.Contains("C:\\Users\\<user>\\Games") && !c1.Contains("DESKTOP-TEST") && c1.Contains("<pc>"), "anon: Windows user + PC name");
    Check(c1.Contains("steam <steamid1> lobby <steamid2>") && c2.Contains("steam <steamid1>"), "anon: Steam ids, same number in every file");
    Check(c1.Contains("peer <ip1>:37015") && c2.Contains("from <ip1>") && c1.Contains("127.0.0.1:37015") && c1.Contains("relay <ip2>:37020"),
          "anon: IPs numbered, the friend's in the VPN too, loopback kept");
    Check(c1.Contains("game 1.0.0.3850") && c1.Contains("launcher v1.2.3.4") && c1.Contains("mod 0.5.38"), "anon: version numbers untouched");
    Check(!c1.Contains("01AB-CDEF-GHJK-MNPQ") && c2.Contains("'<player2>'"), "anon: room code removed; numbering stable");

    // Other mods: loaders, .asi, ReShade; our own winmm.dll and CrimsonTogether.asi are not "other".
    var odir = Path.Combine(Path.GetTempPath(), "CrimsonTogether_othermods_test_" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(odir);
    File.WriteAllText(Path.Combine(odir, Game.Exe), "stand-in");
    Mod.Install(odir);
    Check(OtherMods.Scan(odir, Mod.IsOurLoader).Count == 0 && OtherMods.Summary([]) == "", "other mods: none next to ours");
    File.WriteAllText(Path.Combine(odir, "stamina.asi"), "x");
    File.WriteAllText(Path.Combine(odir, "dxgi.dll"), "x");
    File.WriteAllText(Path.Combine(odir, "ReShade.ini"), "x");
    var other = OtherMods.Scan(odir, Mod.IsOurLoader);
    Check(other.Select(o => o.Name).OrderBy(n => n, StringComparer.Ordinal).SequenceEqual(["ReShade", "dxgi.dll", "stamina.asi"]), "other mods: .asi, dxgi.dll, ReShade found");
    Check(OtherMods.Summary(other).StartsWith("Other mods found: ") && OtherMods.Summary(other).Contains("stamina.asi"), "other mods: one line");
    File.WriteAllText(Path.Combine(odir, "winmm.dll"), "another loader");
    Check(OtherMods.Scan(odir, Mod.IsOurLoader).Any(o => o.Name == "winmm.dll"), "other mods: a foreign winmm.dll is named");

    // Diagnose zip: the right files, cleaned, plus the form; nothing personal left.
    File.Delete(Path.Combine(odir, "winmm.dll"));
    Mod.Install(odir);
    File.WriteAllText(Path.Combine(odir, "CrimsonTogether.log"), log1);
    File.WriteAllText(Path.Combine(odir, "CrimsonTogether.1.log"), "previous session: connected to peer 'Tester2' from 203.0.113.7\r\n");
    File.WriteAllText(Path.Combine(odir, "CrimsonTogether.ini"), "[general]\r\nplayer_name=Rowan\r\n[relay]\r\nroom=01AB-CDEF-GHJK-MNPQ\r\n");
    File.AppendAllText(Path.Combine(odir, "CrimsonTogether.log"), "Mika is in another area\r\n");
    new Settings { Name = "\uae40\ucca0\uc218", FriendName = "Mika", HostCode = "01ABCDEFGHJKMNPQ", JoinCode = "ZZZZCDEFGHJKMNPQ", JoinAddress = "26.5.17.203", SentAddress = "26.5.17.204",
                   GameDir = @"C:\Users\kim77\Games", HorseCopy = true }.Save();
    var zipPath = Path.Combine(odir, "out", "diag.zip");
    List<string> inZip;
    using (new FileStream(Path.Combine(odir, "CrimsonTogether.log"), FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite))  // as the running game holds it
        inZip = Diagnose.Build(zipPath, odir, "Rowan", "9.9.9", new Anonymizer("rowana", "DESKTOP-TEST"));
    using (var z = System.IO.Compression.ZipFile.OpenRead(zipPath))
    {
        var names = z.Entries.Select(e => e.FullName).ToList();
        Check(names.Contains("CrimsonTogether.log") && names.Contains("CrimsonTogether.1.log") && names.Contains("CrimsonTogether.ini") && names.Contains("versions.txt")
              && names.Contains("other-mods.txt") && names.Contains("BUG-REPORT.txt") && inZip.Count == names.Count - 1, "diagnose: files in the zip");
        string Entry(string n) { using var r = new StreamReader(z.GetEntry(n)!.Open()); return r.ReadToEnd(); }
        var all = string.Join("\n", names.Select(Entry));
        Check(!all.Contains("Rowan'") && !all.Contains("player_name=Rowan") && !all.Contains("Tester2") && !all.Contains("76561198000000009")
              && !all.Contains("203.0.113.7") && !all.Contains("01AB-CDEF-GHJK-MNPQ") && !all.Contains("rowana") && !all.Contains("DESKTOP-TEST"),
              "diagnose: nothing personal in any file");
        Check(new[] { "Mika", "01ABCDEFGHJKMNPQ", "ZZZZCDEFGHJKMNPQ", "kim77", "\\uAE40", "26.5.17" }.FirstOrDefault(x => all.Contains(x, StringComparison.OrdinalIgnoreCase)) is null
              && Entry("launcher.json").Contains("\"ShowHorse\": true"), "diagnose: the launcher's settings without names, codes, addresses and folders");
        Check(Entry("CrimsonTogether.1.log").Contains("'<player2>'") && Entry("CrimsonTogether.log").Contains("peer '<player2>'"), "diagnose: same numbering across files");
        Check(Entry("versions.txt").Contains("Launcher: 9.9.9") && Entry("versions.txt").Contains(Game.SupportedBuild)
              && Entry("other-mods.txt").Contains("stamina.asi"), "diagnose: versions + other mods");
        Check(Entry("BUG-REPORT.txt").Contains("send the zip to your friend") && new[] { "CDMP", "http", "Discord", "Nexus" }.All(x => !Diagnose.BugForm.Contains(x) && !Path.GetFileName(Diagnose.DefaultZipPath()).Contains(x)),
              "diagnose: the zip is for the friend, nobody else is named");
    }
    Directory.Delete(odir, true);

    // The settings are replaced in one step: a crash while saving must not cost the code the friend already has.
    using (var reader = new FileStream(Settings.FilePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
    {
        new Settings { Name = "New" }.Save();
        Check(new StreamReader(reader).ReadToEnd().Contains("01ABCDEFGHJKMNPQ") && Settings.Load().Name == "New", "settings: the old file stays whole until the new one is");
    }
    File.WriteAllText(Settings.FilePath, """{"Name": null, "HostCode": null, "Relay": "1.2.3.4:37020"}""");
    Check(Settings.Load() is { Name: not null } && new Model().Relay == $"127.0.0.1:{OwnRelay.Port}", "settings: a damaged file never stops the launcher, and the server of an older one is forgotten");
    File.Delete(Settings.FilePath);

    // Languages: English is the key and the fallback; every table row has both translations, placeholders kept.
    L.Use("ko");
    Check(L.T("Install") == "설치" && L.T("a line with no translation") == "a line with no translation", "lang: Korean + English fallback");
    L.Use("es");
    Check(L.F("Mod {0} installed", "0.5.38") == "Mod 0.5.38 instalado", "lang: Spanish with a placeholder");
    L.Use("xx");
    Check(L.Current == "en" && L.T("Install") == "Install", "lang: unknown language = English");
    foreach (var (en, (es, ko)) in L.Table)
    {
        Check(es.Length > 0 && ko.Length > 0, $"lang: both translations for '{en}'");
        int holes = System.Text.RegularExpressions.Regex.Matches(en, @"\{\d\}").Count;
        Check(System.Text.RegularExpressions.Regex.Matches(es, @"\{\d\}").Count == holes && System.Text.RegularExpressions.Regex.Matches(ko, @"\{\d\}").Count == holes,
              $"lang: placeholders kept in '{en}'");
    }
    L.Use("en");
}

LineTests.Run(Check);
ModelTests.Run(Check);
BadPcTests.Run(Check);
LobbyTests.Run(Check);
PairTests.Run(Check);
ModelTests.OnWindowThread(() =>  // the art belongs to the thread that reads it first
{
    ArtTests.Run(Check);
    return WindowTests.RunAsync(Check);
});
DiscordTests.RunAsync(Check).GetAwaiter().GetResult();
if (Directory.Exists(home)) Directory.Delete(home, true);

Console.WriteLine(failures == 0 ? "All launcher tests passed" : $"{failures} failed");
return failures == 0 ? 0 : 1;
