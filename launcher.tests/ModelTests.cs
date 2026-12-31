// Checks for the launcher without its window (Model.cs) and for the lobby's comparison (LobbyChecks.cs).
using System.Diagnostics;
using System.Windows.Threading;
using Cdmp.Launcher;

internal static class ModelTests
{
    private const uint Old = Game.SupportedPeTimestamp - 1, Now = Game.SupportedPeTimestamp, New = Game.SupportedPeTimestamp + 1;

    /// <summary>A stand-in CrimsonDesert.exe of one build.</summary>
    internal static byte[] FakePe(uint timestamp)
    {
        var b = new byte[0x200];
        b[0] = (byte)'M'; b[1] = (byte)'Z';
        BitConverter.GetBytes(0x80u).CopyTo(b, 0x3C);
        b[0x80] = (byte)'P'; b[0x81] = (byte)'E';
        BitConverter.GetBytes(timestamp).CopyTo(b, 0x88);
        return b;
    }

    /// <summary>A stand-in CrimsonTogether.asi with a version resource.</summary>
    internal static byte[] FakeAsi(int major, int minor, int patch, string filler) =>
        [.. System.Text.Encoding.ASCII.GetBytes(filler), 0xBD, 0x04, 0xEF, 0xFE, 0, 0, 1, 0,
         .. BitConverter.GetBytes((uint)(major << 16 | minor)), .. BitConverter.GetBytes((uint)(patch << 16)), .. new byte[32]];

    public static void Run(Action<bool, string> check)
    {
        Checks(check);
        OtherCoopMod(check);
        OnWindowThread(() => ModelAsync(check));
    }

    /// <summary>On a thread with a message loop, as in the window: the thread rules of Model and Shell are part of the test.</summary>
    internal static void OnWindowThread(Func<Task> work)
    {
        var window = new Thread(() =>
        {
            var loop = Dispatcher.CurrentDispatcher;
            SynchronizationContext.SetSynchronizationContext(new DispatcherSynchronizationContext(loop));
            var all = work();
            all.ContinueWith(_ => loop.BeginInvokeShutdown(DispatcherPriority.Normal));
            Dispatcher.Run();
            all.GetAwaiter().GetResult();
        });
        window.SetApartmentState(ApartmentState.STA);
        window.Start();
        window.Join();
    }

    /// <summary>CDMP, or our own test builds under its name, next to ours: off before a start, never deleted, never on again.</summary>
    private static void OtherCoopMod(Action<bool, string> check)
    {
        var bin = Directory.CreateDirectory(Path.Combine(Path.GetTempPath(), "CrimsonTogether_other_mod_test_" + Guid.NewGuid().ToString("N"))).FullName;
        string InGame(string file) => Path.Combine(bin, file);
        void Put(string file, string content) { Directory.CreateDirectory(Path.GetDirectoryName(InGame(file))!); File.WriteAllText(InGame(file), content); }
        File.WriteAllBytes(InGame(Game.Exe), FakePe(Now));
        Put("winmm.dll", ""); File.WriteAllBytes(InGame("winmm.dll"), Mod.Payload("payload.winmm.dll"));  // CDMP brings the same loader
        Put("cdmp.asi", "a build without any banner");
        Put("cdmp.ini", "CDMP's settings");
        Put("cdmp.user.ini", "the player's");
        Put(@"scripts\co-op\friend.asi", "xx Crimson Desert Multiplayer 0.5.102 xx");
        Put("stamina.asi", "some other mod");
        File.WriteAllBytes(InGame("backup of mine.asi"), Mod.Payload("payload.CrimsonTogether.asi"));

        var off = Mod.SwitchOffDuplicates(bin);
        Mod.Install(bin);
        check(off.Order(StringComparer.Ordinal).SequenceEqual(["backup of mine.asi", "cdmp.asi", @"scripts\co-op\friend.asi"]), "other co-op mod: found by name, by banner, by version information, and in the loader's folders");
        check(Directory.EnumerateFiles(bin, "*.asi", SearchOption.AllDirectories).Select(Path.GetFileName).Order(StringComparer.Ordinal).SequenceEqual(["CrimsonTogether.asi", "stamina.asi"]), "other co-op mod: only ours and mods of another kind load");
        check(Mod.SwitchOffDuplicates(bin).Count == 0 && Mod.State(bin) == ModState.Installed && !File.Exists(InGame("cdmp.asi")), "other co-op mod: stays off");

        // Installed again by the player: off again, and the first one is not written over.
        Put("cdmp.asi", "a newer one");
        check(Mod.SwitchOffDuplicates(bin).SequenceEqual(["cdmp.asi"]) && File.ReadAllText(InGame("cdmp.asi" + Mod.DuplicateSuffix)) == "a build without any banner"
              && File.ReadAllText(InGame("cdmp.asi" + Mod.DuplicateSuffix + "2")) == "a newer one", "other co-op mod: every file switched off is kept");

        // One that cannot be switched off (another program holds it): said, not passed over.
        Put("cdmp.asi", "held");
        bool said = false;
        using (new FileStream(InGame("cdmp.asi"), FileMode.Open, FileAccess.Read, FileShare.Read))
            try { Mod.SwitchOffDuplicates(bin); } catch (InvalidOperationException) { said = true; }
        check(said, "other co-op mod: no start beside one that stays on");

        Mod.Remove(bin);
        check(!File.Exists(InGame("CrimsonTogether.asi")) && File.ReadAllText(InGame("cdmp.asi")) == "held" && File.Exists(InGame("cdmp.asi" + Mod.DuplicateSuffix))
              && File.ReadAllText(InGame("cdmp.ini")) == "CDMP's settings" && File.ReadAllText(InGame("cdmp.user.ini")) == "the player's" && File.Exists(InGame("winmm.dll")),
              "other co-op mod: Remove takes ours only, not its files and not the loader it needs");
        Directory.Delete(bin, true);
    }

    private static async Task ModelAsync(Action<bool, string> check)
    {
        L.Use("en");
        var root = Path.Combine(Path.GetTempPath(), "CrimsonTogether_model_test_" + Guid.NewGuid().ToString("N"));
        var bin = Directory.CreateDirectory(Path.Combine(root, "bin64")).FullName;
        string InGame(string file) => Path.Combine(bin, file);
        string? IniValue(string section, string key) => Ini.Get(File.ReadAllText(InGame("CrimsonTogether.ini")), section, key);
        File.WriteAllBytes(InGame(Game.Exe), FakePe(Now));

        // Never the real Steam, game, Explorer or a server: every way out of the game folder has a stand-in.
        var ran = new List<ProcessStartInfo>();
        string? steamHas = null;
        bool gameRuns = false;
        int? answers = null;  // in so many ms, the relay
        int changed = 0, onOtherThread = 0, uiThread = Environment.CurrentManagedThreadId;
        Model Make(Settings? s = null)
        {
            s ??= new Settings { Name = "Rowan", GameDir = root };
            s.Language = "en";
            var m = new Model(s)
            {
                FindGame = () => steamHas, GameRuns = () => gameRuns, Run = ran.Add,
                FindLines = () => [Scene.Vpn, Scene.HomeNet], Ping = _ => Task.FromResult(answers), OwnRelay = null,
                GameCheckEvery = TimeSpan.FromMilliseconds(20), GameStartsWithin = TimeSpan.FromSeconds(20),
            };
            m.Changed += () => { changed++; if (Environment.CurrentManagedThreadId != uiThread) onOtherThread++; };
            return m;
        }
        async Task Until(Func<bool> so)
        {
            for (int i = 0; i < 500 && !so(); i++) await Task.Delay(10);
        }

        // The game folder: found by itself, picked, and not forgotten when a drive is gone.
        var gone = Path.Combine(root, "unplugged drive");
        var m = Make(new Settings { GameDir = gone });
        await m.RefreshAsync();
        check(m.GameFolder == null && m.StartProblem.Contains("not found") && m.Settings.GameDir == gone, "model: no game, and the old folder is kept");
        check(!(await m.StartAsync()).Ok && !(await m.InstallAsync()).Ok && ran.Count == 0, "model: without a game nothing starts or installs");
        check(!(await m.SetGameFolderAsync(gone)).Ok && m.Settings.GameDir == gone, "model: a folder without the game is refused");
        check((await m.SetGameFolderAsync(root)).Ok && m.GameFolder == bin && m.Settings.GameDirChosen, "model: the picked folder is used");
        steamHas = bin;
        m = Make(new Settings());
        await m.RefreshAsync();
        check(m.GameFolder == bin && Settings.Load().GameDir == bin && !m.Settings.GameDirChosen, "model: Steam's game is found and remembered");
        steamHas = null;
        check(m.ModState == ModState.NotInstalled && m.BuildProblem == "" && m.StartProblem == "" && m.Info(false).GameBuild == Now, "model: this PC is ready to start");

        // A wrong game version stops a Start before anything is written.
        File.WriteAllBytes(InGame(Game.Exe), FakePe(New));
        var said = await m.StartAsync();
        check(!said.Ok && said.Text == m.BuildProblem && said.Text == m.StartProblem && !File.Exists(InGame("CrimsonTogether.asi")) && ran.Count == 0, "model: wrong game version, no start");
        File.WriteAllText(InGame("stamina.asi"), "another mod");
        await m.RefreshAsync();
        check(m.BuildProblem.StartsWith("Your Crimson Desert") && m.OtherModsText.StartsWith("Other mod"), "model: the last look is told in words");
        File.Delete(InGame("stamina.asi"));
        File.WriteAllBytes(InGame(Game.Exe), FakePe(Now));

        // Start: ours in place of an official mod with a higher version, a CrimsonTogether.ini that never updates or tells, one launch.
        Mod.Install(bin);
        File.WriteAllBytes(InGame("CrimsonTogether.asi"), FakeAsi(99, 0, 0, "official"));
        File.WriteAllText(InGame("CrimsonTogether.ini"), "[net]\r\nban_list=mine.txt\r\n[update]\r\nauto=1\r\n[report]\r\nlive_log=1\r\n[overlay]\r\nlanguage=es\r\n");
        File.WriteAllText(InGame("CrimsonTogether.user.ini"), "[update]\r\nauto=1\r\n[report]\r\nlive_log=1\r\n[coop]\r\ndelay_ms=450\r\n");
        L.Use("es");
        m = Make();
        await m.RefreshAsync();
        check(m.ModState == ModState.Different && m.ModText.Contains("99.0.0") && m.ModText.Contains(Model.ModVersion), "model: a newer official mod is not ours");
        var first = m.StartAsync();
        var second = m.StartAsync();
        check(ReferenceEquals(first, second), "model: a double click is one start");
        check((await first).Ok && (await m.StartAsync()).Ok && ran.Count == 1 && ran[0].FileName == "steam://rungameid/3321460", "model: the game is started once, through Steam");
        check(m.ModState == ModState.Installed && File.ReadAllBytes(InGame("CrimsonTogether.asi")).SequenceEqual(Mod.Payload("payload.CrimsonTogether.asi")), "model: Start puts in our mod");
        check(IniValue("overlay", "language") == "en" && IniValue("net", "ban_list") == "mine.txt" && IniValue("coop", "delay_ms") == "450", "model: always English, player's own settings kept");
        check(IniValue("net", "role") == "host" && IniValue("relay", "server") == $"127.0.0.1:{OwnRelay.Port}" && IniValue("relay", "room") == RoomCode.Format(m.LobbyCode!) && File.Exists(InGame("CrimsonTogether.ini.before-launcher")), "model: role, code and the first CrimsonTogether.ini's copy");

        // What the friend sees of the game: starting, running, closed.
        await Until(() => m.GameRun == GameRun.Starting);
        check(m.Info(true) is { Game: GameRun.Starting, Ready: true }, "model: the game is starting");
        gameRuns = true;
        await Until(() => m.GameRun == GameRun.Running);
        check(m.GameRun == GameRun.Running && m.StartProblem.Contains("already open"), "model: the game runs");
        gameRuns = false;
        await Until(() => m.GameRun == GameRun.Closed);
        check(m.GameRun == GameRun.Closed && m.StartProblem == "", "model: the game was closed");

        // Closed and started again before the launcher noticed (it asks every 2 seconds): the friend must see the new start.
        gameRuns = true;
        await m.RefreshAsync();
        await Until(() => m.GameRun == GameRun.Running);
        m.GameCheckEvery = TimeSpan.FromMilliseconds(400);
        await Task.Delay(100);  // the watcher now waits for its next look
        gameRuns = false;
        m.LaunchAgainAfter = TimeSpan.Zero;
        check((await m.StartAsync()).Ok && ran.Count == 2, "model: started again right after closing");
        await Until(() => m.GameRun != GameRun.Running);
        check(m.GameRun == GameRun.Starting, "model: a quick restart counts as starting, not as closed");
        gameRuns = true;
        await Until(() => m.GameRun == GameRun.Running);
        check(m.GameRun == GameRun.Running, "model: and is still watched");
        gameRuns = false;
        await Until(() => m.GameRun == GameRun.Closed);
        ran.RemoveAt(1);

        // Moved away since the last look.
        File.Move(InGame(Game.Exe), InGame("moved"));
        said = await m.StartAsync();
        check(!said.Ok && said.Text.Contains("not found") && ran.Count == 1, "model: a game that is gone at Start is said to be gone");
        File.Move(InGame("moved"), InGame(Game.Exe));
        await m.RefreshAsync();

        // Off, on, remove.
        check((await m.TurnOffAsync()).Ok && m.ModState == ModState.Off, "model: turned off");
        m = Make();
        await m.RefreshAsync();
        said = await m.StartAsync();
        check(!said.Ok && said.Text.Contains("off") && ran.Count == 1, "model: a mod that is off stops the start");
        check((await m.TurnOnAsync()).Ok && m.ModState == ModState.Installed && m.StartProblem == "", "model: turned on");
        check((await m.RemoveAsync()).Ok && m.ModState == ModState.NotInstalled && File.Exists(InGame("CrimsonTogether.ini")), "model: removed, settings kept");
        File.Delete(InGame("CrimsonTogether.ini"));
        File.WriteAllText(InGame("CrimsonTogether.ini.asi"), "Crimson Desert Multiplayer 0.4.3");
        said = await m.InstallAsync();
        check(said.Ok && said.Text.Contains("CrimsonTogether.ini.asi") && IniValue("net", "transport") == "relay",
              "model: Install writes CrimsonTogether.ini too, and says that a second copy was switched off");
        // A CrimsonTogether.ini nobody can write: then not our mod either, or it would run with the old file and update itself away.
        Mod.Remove(bin);
        File.WriteAllText(InGame("CrimsonTogether.ini"), "[update]\r\nauto=1\r\n");
        File.SetAttributes(InGame("CrimsonTogether.ini"), FileAttributes.ReadOnly);
        said = await m.InstallAsync();
        check(!said.Ok && said.Text.StartsWith("The game folder could not be read or changed") && !File.Exists(InGame("CrimsonTogether.asi")), "model: no mod without our CrimsonTogether.ini, and it is said in the player's language");
        File.SetAttributes(InGame("CrimsonTogether.ini"), FileAttributes.Normal);
        check((await m.InstallAsync()).Ok, "model: installed again");
        // A CrimsonTogether.asi that may not even be read (a virus scanner has it): the game is still found.
        var closed = new FileInfo(InGame("CrimsonTogether.asi")).GetAccessControl();
        var rule = new System.Security.AccessControl.FileSystemAccessRule(System.Security.Principal.WindowsIdentity.GetCurrent().User!,
            System.Security.AccessControl.FileSystemRights.ReadData, System.Security.AccessControl.AccessControlType.Deny);
        closed.AddAccessRule(rule);
        new FileInfo(InGame("CrimsonTogether.asi")).SetAccessControl(closed);
        await m.RefreshAsync();
        check(m.GameFolder == bin && m.ModState == ModState.Different, "model: an unreadable mod file does not hide the game");
        closed.RemoveAccessRule(rule);
        new FileInfo(InGame("CrimsonTogether.asi")).SetAccessControl(closed);
        File.WriteAllText(InGame("winmm.dll"), "another mod");
        await m.RefreshAsync();
        check(m.ModState == ModState.ForeignLoader && m.StartProblem == m.ModText && m.OtherModsText == "", "model: another mod's loader is said once");
        File.Delete(InGame("winmm.dll"));

        // Codes and the friend.
        m = Make(new Settings { GameDir = root, HostCode = "damaged file", JoinCode = "x" });
        await m.RefreshAsync();
        check(RoomCode.Normalize(m.LobbyCode) != null && m.Settings.JoinCode == null, "model: codes damaged in the file are not used");
        check(!m.Join("hello") && m.Settings.Host, "model: no code, no change of role");
        m.Settings.Host = false;
        said = await m.StartAsync();
        check(m.LobbyCode == null && !said.Ok && said.Text.Contains("invite"), "model: no start as guest without an invite");
        var friend = Make();
        await friend.RefreshAsync();
        check(friend.Invite.EndsWith($": {RoomCode.Format(friend.LobbyCode!)} {Scene.Address}"), $"model: the invite has code and address ({friend.Invite})");
        check(!m.Join(RoomCode.Format(friend.LobbyCode!)) && m.CodeHint(friend.LobbyCode!) is (null, var missing) && missing.StartsWith("No address in it."), "model: a code without an address is not enough, and it is said");
        check(m.Join(friend.Invite) && !m.Settings.Host && m.LobbyCode == friend.LobbyCode && m.CodeHint(friend.Invite).Good == true, "model: a pasted invite is enough to join");
        check(!friend.Join(friend.Invite) && friend.Settings.Host && friend.CodeHint(friend.Invite) is (false, var own) && own.Contains("your own invite"), "model: nobody joins their own lobby");
        check(m.CodeHint(" ") is (null, "The whole message, as your friend sent it") && m.CodeHint("4k7q-m2xp 9tbd") is (null, "12 of 16 signs"), "model: how much of a code is there");
        check((await m.StartAsync()).Ok && IniValue("net", "role") == "guest" && IniValue("relay", "server") == $"{Scene.Address}:{OwnRelay.Port}" && IniValue("relay", "room") == RoomCode.Format(friend.LobbyCode!), "model: joins with that code, at the friend's address");
        friend.Met("Mika=\n" + new string('x', 5000));
        check(friend.Settings.FriendName == "Mika" + new string('x', 20) && friend.FriendHasInvite, "model: the friend's name is cleaned, and they have the invite");
        friend.Met("Mika");
        friend.Settings.SentAddress = "26.9.9.9";
        check(!friend.FriendHasInvite, "model: with another address the friend needs a new invite");
        friend.NewCode();
        check(friend.Settings is { FriendName: "Mika", FriendHasCode: false } && Settings.Load() is { FriendName: "Mika", Host: true }, "model: the friend is remembered, a new code is new to them");
        // "Play with Mika" must never lead to somebody else: another code is another friend until we meet.
        check(friend.Join(RoomCode.Format(friend.Settings.JoinCode = RoomCode.New()) + " 26.1.2.3") && friend.Settings.FriendName == "Mika", "model: the same code keeps the friend");
        check(friend.Join(RoomCode.New() + " 26.1.2.3") && friend.Settings is { FriendName: "", FriendHasCode: false }, "model: another code forgets who was behind the old one");
        friend.Host();
        check(!friend.UseToughness("9\r\nshare_story=1") && friend.UseToughness("2") && friend.Settings.EnemyHpScale == "2", "model: only a toughness we offer is taken");
        check(friend.Info(false) is { Name: "Rowan", LauncherVersion: "0.6.3", ShareStory: false, EnemyHpScale: "2", Voice: true, Ready: false, PingMs: null } info
              && info.ModVersion == Mod.EmbeddedVersion()!.ToString() && info.ModId.Length == 16
              && Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(Mod.Payload("payload.CrimsonTogether.asi"))).StartsWith(info.ModId, StringComparison.OrdinalIgnoreCase), "model: what the friend's launcher is told");

        // Connection, public games, help.
        check(m is { ConnectionGood: true, ConnectionText: "Radmin VPN found" } && Make().ConnectionText == "Checking the connection", "model: a way to the friend, not measured yet");
        await m.PingAsync();
        check(!m.ConnectionGood && m.ConnectionText == "The friend's PC does not answer", "model: no answer from the friend's PC");
        answers = 30;
        await m.PingAsync();
        check(m is { ConnectionGood: true, ConnectionText: "Connection good" }, "model: the way to the friend is good");
        File.Delete(InGame("CrimsonTogether.ini"));
        File.WriteAllText(InGame("dinput8.dll"), "another mod");
        File.WriteAllText(InGame("winmm.dll"), "another mod");
        await m.RefreshAsync();
        check(m.ShowOtherMod().Ok && ran[^1].Arguments.Contains(InGame("winmm.dll")), "model: of the other mods the one in our place is shown");
        File.Delete(InGame("winmm.dll"));
        await m.RefreshAsync();
        check(m.ModState != ModState.ForeignLoader && m.OtherModFile == InGame("dinput8.dll"), "model: else the first one");
        File.Delete(InGame("dinput8.dll"));
        var zip = Path.Combine(root, "zip", "diag.zip");
        ran.Clear();
        check((await m.MakeDiagnoseZipAsync(zip)).Ok && File.Exists(zip) && ran.Single().Arguments.Contains(zip), "model: the zip is made and shown");
        using (var z = System.IO.Compression.ZipFile.OpenRead(zip))
        using (var r = new StreamReader(z.GetEntry("versions.txt")!.Open()))
            check(r.ReadToEnd() is var told && told.Contains("Connection: guest, networks: Radmin VPN, Home network, relay on the host's PC: answers in 30 ms") && !told.Contains("26."), "model: and says what the way to the friend is like");
        check(m.ShowLauncherFile().Ok && ran[^1].FileName == "explorer.exe" && ran[^1].Arguments.Contains(Environment.ProcessPath!), "model: the launcher's own file is shown");
        m.Run = _ => throw new System.ComponentModel.Win32Exception(2);
        check(m.Open(Model.GuideUrl) is { Ok: false, Text.Length: > 0 }, "model: a page that doesn't open is said, not thrown");

        check(changed > 20 && onOtherThread == 0, $"model: Changed always comes on the window's thread ({changed}, {onOtherThread} elsewhere)");
        Directory.Delete(root, true);
    }

    private static void Checks(Action<bool, string> check)
    {
        L.Use("en");
        var rowan = new LobbyInfo("Rowan", "0.7.0", "0.6.0", "aaaaaaaaaaaaaaaa", Now, 20, false, "1.5", true, true, GameRun.Closed);
        var mika = rowan with { Name = "Mika" };
        static LobbyCheck One(CheckKind kind, LobbyInfo me, LobbyInfo? friend, bool iHost = true) => LobbyChecks.Compare(me, friend, iHost)[(int)kind];

        var good = LobbyChecks.Compare(rowan, mika, true);
        check(good.All(c => c is { Fine: true, Blocks: false, Who: Actor.Nobody, Action: CheckAction.None, Text: "" }) && good.Select(c => c.Kind).SequenceEqual(Enum.GetValues<CheckKind>()), "checks: all good, in order");
        check(good.Select(c => c.Short).SequenceEqual(["0.6.0", "1.0.0.4090", "Good", "Not shared", "Tougher", "On"]) && good.All(c => c.Coin == Coin.Full), "checks: their words");
        check(good.Select(LobbyChecks.ForBoth).SequenceEqual(["0.6.0 on both PCs", "1.0.0.4090 on both PCs", "Good for both", "Not shared", "Tougher for both", "On for both"]), "checks: their words on Ready");
        check(LobbyChecks.Compare(rowan, null, true) is var half && half.All(c => c is { Fine: true, Coin: Coin.Half }) && half.Select(c => c.Short).SequenceEqual(["0.6.0", "1.0.0.4090", "Ready", "Not shared", "Tougher", "On"]), "checks: my half while nobody is here");

        // The mod: the newer side sends its launcher file; the host does when only the build differs.
        var older = mika with { ModVersion = "0.5.9", ModId = "bbbbbbbbbbbbbbbb" };
        check(One(CheckKind.Mod, rowan, older, false) is { Fine: false, Blocks: true, Coin: Coin.Bad, Who: Actor.Me, Action: CheckAction.ShowLauncherFile, Title: "Mika has an older mod.", Theirs: true } send && send.Text.StartsWith("Send Mika your launcher file"), "checks: newer mod here");
        check(One(CheckKind.Mod, older, rowan) is { Fine: false, Blocks: true, Who: Actor.Friend, Action: CheckAction.None, Title: "Rowan has a newer mod.", Theirs: true } ask && ask.Text.StartsWith("Ask Rowan for the launcher file"), "checks: older mod here");
        check(One(CheckKind.Mod, rowan, mika with { ModVersion = "0.10.0", ModId = "b" }).Who == Actor.Friend, "checks: mod versions compare as numbers");
        var rebuilt = mika with { ModId = "bbbbbbbbbbbbbbbb" };
        check(One(CheckKind.Mod, rowan, rebuilt, true).Action == CheckAction.ShowLauncherFile && One(CheckKind.Mod, rowan, rebuilt, false) is { Who: Actor.Friend, Action: CheckAction.None }, "checks: same number, other build: the host sends theirs");

        // The game: Steam updates the older one, unless the newer one is too new for the mod both have.
        check(One(CheckKind.Game, rowan with { GameBuild = Old }, mika) is { Blocks: true, Who: Actor.Me, Action: CheckAction.OpenSteam, Theirs: false } mine && mine.Text.Contains("Let Steam update"), "checks: my game is older");
        check(One(CheckKind.Game, rowan, mika with { GameBuild = Old }) is { Blocks: true, Who: Actor.Friend, Title: "Mika's game is older.", Theirs: true }, "checks: the friend's game is older");
        check(One(CheckKind.Game, rowan, mika with { GameBuild = New }) is { Blocks: true, Who: Actor.Nobody } tooNew && tooNew.Text.Contains("new launcher file"), "checks: never told to update to a game the mod can't do");
        check(One(CheckKind.Game, rowan with { GameBuild = New }, mika with { GameBuild = New }).Blocks, "checks: the same game on both, but not the mod's");
        check(One(CheckKind.Game, rowan with { GameBuild = 0 }, mika) is { Who: Actor.Me, Action: CheckAction.PickGameFolder } && One(CheckKind.Game, rowan, mika with { GameBuild = 0 }).Who == Actor.Friend, "checks: a game that was not found");

        // Quests, enemies, voice: said, with each one's own button, but never in the way.
        var sharing = rowan with { ShareStory = true };
        check(One(CheckKind.Quests, sharing, mika) is { Fine: false, Blocks: false, Coin: Coin.Half, Short: "Only you", Action: CheckAction.TurnMySharingOff }
              && One(CheckKind.Quests, mika, sharing) is { Fine: false, Blocks: false, Coin: Coin.None, Short: "Only Rowan", Action: CheckAction.TurnMySharingOn, Title: "Only Rowan shares quests." }, "checks: only one shares quests");
        check(One(CheckKind.Quests, sharing, sharing) is { Fine: true, Short: "Shared" }, "checks: both share quests");
        var normal = mika with { EnemyHpScale = "1" };
        check(One(CheckKind.Enemies, rowan, normal, true).Action == CheckAction.SendMyToughness && One(CheckKind.Enemies, normal, rowan, false).Action == CheckAction.UseTheirToughness
              && One(CheckKind.Enemies, rowan, normal) is { Coin: Coin.Half, Short: "You: Tougher" } other && LobbyChecks.ForBoth(other) == other.Short, "checks: the host's toughness goes to the guest");
        check(One(CheckKind.Voice, rowan, mika with { Voice = false }) is { Fine: false, Blocks: false, Short: "Only you", Action: CheckAction.TurnMyVoiceOff }, "checks: voice chat needs both");
        // A long name stands only under its medallion.
        check(One(CheckKind.Mod, rowan, older with { Name = "Alexandria Winterbourne" }) is { Title: "Your friend has an older mod." } far && far.Text.StartsWith("Send your friend "), "checks: no long name in a sentence");
        // Only the guest measures: the host's own value never counts.
        check(One(CheckKind.Connection, rowan, mika with { PingMs = 400 }) is { Fine: false, Blocks: false, Short: "Slow" } slow && slow.Text.Contains("400 ms") && One(CheckKind.Connection, mika with { PingMs = 400 }, rowan, false) == slow
              && One(CheckKind.Connection, rowan, mika with { PingMs = null }) is { Fine: false, Text: "" }, "checks: a slow or unknown connection, the same on both screens");

        // Whatever the two tell each other, their screens fit together: same verdict, and never both waiting for the other.
        LobbyInfo[] any = [.. from mod in new[] { ("0.6.0", "a"), ("0.6.0", "b"), ("0.5.0", "c"), ("?", "d") } from game in new uint[] { 0, Old, Now, New }
                              from ping in new int?[] { null, 20, 900 } from odd in new[] { false, true }
                              select rowan with { ModVersion = mod.Item1, ModId = mod.Item2, GameBuild = game, PingMs = ping, ShareStory = odd, Voice = odd, EnemyHpScale = odd ? "2" : "1" }];
        int bad = 0;
        foreach (var a in any)
            foreach (var b in any)
                foreach (var (x, y) in LobbyChecks.Compare(a, b, true).Zip(LobbyChecks.Compare(b, a, false)))
                    if (x.Fine != y.Fine || x.Blocks != y.Blocks || (x.Who == Actor.Nobody) != (y.Who == Actor.Nobody) || (x.Who == Actor.Friend && y.Who == Actor.Friend)
                        || (x.Kind == CheckKind.Mod && !x.Fine && (x.Action == CheckAction.ShowLauncherFile) == (y.Action == CheckAction.ShowLauncherFile))) bad++;
        check(bad == 0, $"checks: both screens agree ({bad} pairs do not)");
    }
}
