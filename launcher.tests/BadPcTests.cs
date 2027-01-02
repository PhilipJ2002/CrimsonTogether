// What goes wrong on a player's PC: a second mod, files that are half written, locked or taken away. After each the game
// folder is in order and what the player reads is true.
using System.Diagnostics;
using Cdmp.Launcher;

internal static class BadPcTests
{
    private static readonly byte[] Ours = Mod.Payload("payload.CrimsonTogether.asi");

    public static void Run(Action<bool, string> check) => ModelTests.OnWindowThread(async () =>
    {
        L.Use("en");
        await SecondModAsync(check);
        await HalfWrittenAsync(check);
        await TakenAwayAsync(check);
        await OtherLoaderAsync(check);
        await OldSettingsAsync(check);
        SettingsInUse(check);
    });

    /// <summary>A model on a stand-in game folder. Never the real game, Steam or relay.</summary>
    private static async Task<(Model Model, string Bin, List<ProcessStartInfo> Ran)> MakeAsync(Action<string>? before = null)
    {
        var bin = Directory.CreateDirectory(Path.Combine(Path.GetTempPath(), "CrimsonTogether_badpc_test_" + Guid.NewGuid().ToString("N"), "bin64")).FullName;
        File.WriteAllBytes(Path.Combine(bin, Game.Exe), ModelTests.FakePe(Game.SupportedPeTimestamp));
        before?.Invoke(bin);
        var ran = new List<ProcessStartInfo>();
        var m = new Model(new Settings { Name = "Rowan", GameDir = bin })
        {
            FindGame = () => null, GameRuns = () => false, Run = ran.Add, GameStartsWithin = TimeSpan.Zero, LaunchAgainAfter = TimeSpan.Zero,
        };
        await m.RefreshAsync();
        return (m, bin, ran);
    }

    private static void Put(string bin, string file, byte[] data)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(Path.Combine(bin, file))!);
        File.WriteAllBytes(Path.Combine(bin, file), data);
    }

    private static async Task SecondModAsync(Action<bool, string> check)
    {
        var official = ModelTests.FakeAsi(99, 0, 0, "Crimson Desert Multiplayer");
        string[] second = ["cdmp (1).asi", "cdmp-0.6.15.asi", @"scripts\CrimsonTogether.asi", @"plugins\CrimsonTogether.asi", @"update\old.asi"];
        var (m, bin, ran) = await MakeAsync(bin =>
        {
            Put(bin, "CrimsonTogether.asi", official);
            foreach (var f in second) Put(bin, f, f.Contains("(1)") ? Ours : official);
            Put(bin, @"scripts\stamina.asi", "another mod"u8.ToArray());
        });
        // Everything the loader would load, as Mod.SwitchOffDuplicates must see it: bin64 and its three folders.
        string[] Loaded() => [.. Directory.EnumerateFiles(bin, "*.asi", SearchOption.AllDirectories).Select(f => Path.GetRelativePath(bin, f)).Order()];

        check(m.OtherModsText.Contains(@"scripts\stamina.asi"), $"bad pc: a mod in the loader's other folders is named: '{m.OtherModsText}'");
        var said = await m.StartAsync();
        check(File.Exists(Path.Combine(bin, "CrimsonTogether_launched.txt")), "bad pc: the mod is told that the launcher started the game");
        check(said.Ok && ran.Count == 1 && Loaded().SequenceEqual(["CrimsonTogether.asi", @"scripts\stamina.asi"]) && File.ReadAllBytes(Path.Combine(bin, "CrimsonTogether.asi")).SequenceEqual(Ours),
              $"bad pc: only our mod is left, wherever another one was: {string.Join(", ", Loaded())}");
        check(second.All(said.Text.Contains), $"bad pc: and each one is named: '{said.Text}'");

        // One that cannot be renamed: no game with two mods, and the player learns which file it is.
        Put(bin, "cdmp-0.6.15.asi", official);
        using (new FileStream(Path.Combine(bin, "cdmp-0.6.15.asi"), FileMode.Open, FileAccess.Read, FileShare.Read))
            said = await m.StartAsync();
        check(!said.Ok && said.Text.Contains("cdmp-0.6.15.asi") && ran.Count == 1, $"bad pc: a second mod that stays stops the start: {said}");

        // "The game now starts without it" has to be true.
        said = await m.TurnOffAsync();
        check(said.Ok && Loaded().SequenceEqual([@"scripts\stamina.asi"]), $"bad pc: off means no second mod either: {string.Join(", ", Loaded())}");
        Directory.Delete(Path.GetDirectoryName(bin)!, true);
    }

    /// <summary>A disk that is full, or a launcher closed while it writes: here a locked piece of the file makes the writing stop in the middle.</summary>
    private static async Task HalfWrittenAsync(Action<bool, string> check)
    {
        var official = new byte[2 << 20];
        const string ini = "[net]\r\nban_list=mine.txt\r\n";
        var (m, bin, _) = await MakeAsync(bin =>
        {
            Put(bin, "CrimsonTogether.asi", official);
            File.WriteAllText(Path.Combine(bin, "CrimsonTogether.ini"), ini);
            File.WriteAllText(Path.Combine(bin, "CrimsonTogether.ini.before-launcher"), ini);
        });
        async Task<byte[]> InstallWith(string file, long lockedAt)
        {
            using (var other = new FileStream(Path.Combine(bin, file), FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
            {
                other.Lock(lockedAt, 100);
                await m.InstallAsync();
            }
            return File.ReadAllBytes(Path.Combine(bin, file));
        }
        // With an empty one the mod goes by its own defaults, not by what was chosen here.
        var text = System.Text.Encoding.UTF8.GetString(await InstallWith("CrimsonTogether.ini", 6000));
        check(text == ini || (Ini.Get(text, "relay", "room") != null && Ini.Get(text, "coop", "share_story") == "0"), $"bad pc: CrimsonTogether.ini is never half written ({text.Length} characters)");
        var asi = await InstallWith("CrimsonTogether.asi", 1 << 20);
        check(asi.SequenceEqual(official) || asi.SequenceEqual(Ours), $"bad pc: the mod file is never half written ({asi.Length} of {Ours.Length} bytes)");
        check((await m.InstallAsync()).Ok && m.ModState == ModState.Installed && !Directory.EnumerateFiles(bin, "*.part").Any(), "bad pc: the next try works, and nothing is left over");
        Directory.Delete(Path.GetDirectoryName(bin)!, true);
    }

    /// <summary>A virus scanner takes the mod out of the folder as soon as it is there.</summary>
    private static async Task TakenAwayAsync(Action<bool, string> check)
    {
        var (m, bin, ran) = await MakeAsync();
        // The look after the change asks for the game's folder: that is when the scanner has been.
        m.FindGame = () => { File.Delete(Path.Combine(bin, "CrimsonTogether.asi")); return bin; };
        foreach (var work in new Func<Task<Outcome>>[] { m.StartAsync, m.InstallAsync })
        {
            m.Settings.GameDir = null;
            var said = await work();
            check(!said.Ok && said.Text.Contains("virus scanner") && ran.Count == 0, $"bad pc: no game without the mod when it was taken away: {said}");
        }
        Directory.Delete(Path.GetDirectoryName(bin)!, true);
    }

    /// <summary>Another mod's winmm.dll: what the player is told to do has to lead on.</summary>
    private static async Task OtherLoaderAsync(Action<bool, string> check)
    {
        var (m, bin, ran) = await MakeAsync(bin =>
        {
            Put(bin, "winmm.dll", "another mod's loader"u8.ToArray());
            Put(bin, "CrimsonTogether.asi", Ours);  // put in by hand
        });
        var said = await m.StartAsync();
        check(!said.Ok && ran.Count == 0 && said.Text == m.StartProblem && !said.Text.Contains("by hand"), $"bad pc: putting the mod in by hand is no way past another mod's winmm.dll: {said}");
        File.Delete(Path.Combine(bin, "winmm.dll"));
        check(said.Text.Contains("Move it out") && (await m.StartAsync()).Ok && m.ModState == ModState.Installed, "bad pc: moving it out is");
        Directory.Delete(Path.GetDirectoryName(bin)!, true);
    }

    /// <summary>launcher.json of the launcher before this one, with everything on that is gone now.</summary>
    private static async Task OldSettingsAsync(Action<bool, string> check)
    {
        var (_, bin, ran) = await MakeAsync();
        var old = new { Name = "Rowan", GameDir = Path.GetDirectoryName(bin), AutoUpdate = true, HostCode = "01ABCDEFGHJKMNPQ", JoinCode = (string?)null, Host = true, Relay = "1.2.3.4:37020",
            Contact = "rowan#1", LiveLog = true, PublicRoom = true, PublicName = "come in", Language = "ko", Voice = false, VoiceKey = 0x56, EnemyHpScale = "2", ShareStory = true, Villagers = false };
        File.WriteAllText(Settings.FilePath, System.Text.Json.JsonSerializer.Serialize(old));
        var m = new Model { FindGame = () => null, GameRuns = () => false, Run = ran.Add, GameStartsWithin = TimeSpan.Zero };
        await m.RefreshAsync();
        var said = await m.StartAsync();
        var ini = File.ReadAllText(Path.Combine(bin, "CrimsonTogether.ini"));
        check(said.Ok && ran.Count == 1 && m.LobbyCode == old.HostCode && m.GameFolder == bin, $"bad pc: the old launcher's settings still work: {said}");
        check(Ini.Get(ini, "relay", "server") == $"127.0.0.1:{OwnRelay.Port}", "bad pc: its server is not used any more");
        check(new[] { ("report", "live_log"), ("update", "auto"), ("relay", "public") }.All(k => Ini.Get(ini, k.Item1, k.Item2) is null or "0"), "bad pc: its log sharing, updates and public game do nothing any more");
        check(Ini.Get(ini, "voice", "ptt_key") == "86" && Ini.Get(ini, "voice", "enabled") == "0" && Ini.Get(ini, "coop", "enemy_hp_scale") == "2" && Ini.Get(ini, "coop", "share_story") == "1" && L.Current == "en",
              "bad pc: its co-op settings count, in English");
        check(Ini.Get(ini, "coop", "suppress_people") == "1", "bad pc: its villagers box was off by default, so the update turns it on");
        Directory.Delete(Path.GetDirectoryName(bin)!, true);
        File.Delete(Settings.FilePath);
    }

    /// <summary>A virus scanner or a second launcher has the settings open while this one starts.</summary>
    private static void SettingsInUse(Action<bool, string> check)
    {
        var code = new Model(new Settings { Name = "Rowan" }).Settings.HostCode;
        var other = new FileStream(Settings.FilePath, FileMode.Open, FileAccess.Read, FileShare.None);
        var closes = Task.Run(async () => { await Task.Delay(200); other.Dispose(); });
        var m = new Model();
        closes.Wait();
        check(m.Settings.HostCode == code && Settings.Load().HostCode == code, "bad pc: settings in use for a moment do not cost the code the friend has");
        File.Delete(Settings.FilePath);
    }
}
