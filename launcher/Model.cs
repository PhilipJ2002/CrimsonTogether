// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Runtime.CompilerServices;

namespace Cdmp.Launcher;

/// <summary>What came of something the player asked for. Ok = false: it did not work, and Text says why.</summary>
internal sealed record Outcome(bool Ok, string Text);

/// <summary>
/// Everything the launcher does besides the lobby (Lobby.cs), without a window.
/// Threads: make it and use it on the window's thread only. Changed comes on that thread, and so does everything after an
/// await; slow work goes to other threads by itself. A method called again while it still runs (a double click) does
/// nothing new: both calls get the same answer. No method throws.
/// </summary>
internal sealed class Model
{
    /// <summary>"Get Radmin VPN": its makers' page. The player downloads and installs it.</summary>
    public const string VpnUrl = "https://www.radmin-vpn.com/";
    /// <summary>"Guide and source": the page of this mod.</summary>
    public const string GuideUrl = "https://github.com/PhilipJ2002/CrimsonTogether";

    public static readonly string LauncherVersion = typeof(Model).Assembly.GetName().Version?.ToString(3) ?? "?";
    /// <summary>The mod this launcher carries, "0.5.102".</summary>
    public static readonly string ModVersion = Mod.EmbeddedVersion()?.ToString() ?? "?";

    // What reaches beyond the game folder. The tests put stand-ins here: they never start the game or call a server.
    internal Func<string?> FindGame = Game.Find;
    internal Func<bool> GameRuns = Game.Running;
    internal Action<ProcessStartInfo> Run = p => Process.Start(p)?.Dispose();
    internal Func<IReadOnlyList<Line>> FindLines = Line.All;
    internal Func<string, Task<int?>> Ping = relay => RelayPing.MeasureAsync(relay);
    internal OwnRelay? OwnRelay = new();
    /// <summary>Instead of the real address, "host:port".</summary>
    internal string? RelayAt;
    internal TimeSpan GameCheckEvery = TimeSpan.FromSeconds(2), GameStartsWithin = TimeSpan.FromMinutes(3), LaunchAgainAfter = TimeSpan.FromSeconds(10);

    /// <summary>What the last look at the game folder found.</summary>
    private sealed record Seen(string? Bin, uint Build = 0, string? Version = null, string? BuildProblem = null,
                               ModState Mod = ModState.NotInstalled, Version? Installed = null, string OtherMods = "", string? OtherModFile = null);
    private Seen _seen = new(Bin: null);
    private bool _watching;
    private Stopwatch? _sinceLaunch;  // not the time of day: Windows may correct that by hours while they play
    private readonly Dictionary<string, Task<Outcome>> _running = [];
    private readonly SemaphoreSlim _folder = new(1, 1);

    /// <summary>Some property below has a new value: read again what you show.</summary>
    public event Action? Changed;

    public Model(Settings? settings = null)
    {
        Settings = settings ?? Settings.Load();
        L.Use("en");  // English only, whatever Windows or an old launcher.json says
        if (RoomCode.Normalize(Settings.HostCode) is { } code) Settings.HostCode = code;
        else NewCode();
        Settings.JoinCode = RoomCode.Normalize(Settings.JoinCode);
        Settings.JoinAddress = Line.Find(Settings.JoinAddress);
    }

    // ------------------------------------------------------------ settings, codes, the friend

    /// <summary>The player's choices. Change them freely, then call Save.</summary>
    public Settings Settings { get; }

    public void Save()
    {
        Settings.Save();
        Changed?.Invoke();
    }

    /// <summary>The player's name as the friend sees it: at most 24 plain characters, "Player" when nothing is left.</summary>
    public string Name => Ini.CleanName(Settings.Name);

    /// <summary>The code of the role in Settings.Host, 16 characters (RoomCode.Format shows it); null = no friend's invite yet, or an old one without an address.</summary>
    public string? LobbyCode => Settings.Host ? Settings.HostCode : Settings.JoinAddress != null ? Settings.JoinCode : null;

    /// <summary>This player hosts, with their own code.</summary>
    public void Host()
    {
        Settings.Host = true;
        Save();
    }

    /// <summary>This player joins with the invite in what they pasted; the code alone will do for the friend of last time. False = no code or no address in it, or their own.</summary>
    public bool Join(string text)
    {
        if (RoomCode.Find(text) is not { } code || code == Settings.HostCode || AddressOf(code, text) is not { } address) return false;
        Settings.Host = false;
        // Who is behind another code is only known when we meet: "Play with Mika" must not lead to somebody else.
        if (code != Settings.JoinCode) (Settings.FriendName, Settings.FriendHasCode) = ("", false);
        (Settings.JoinCode, Settings.JoinAddress) = (code, address);
        Save();
        return true;
    }

    private string? AddressOf(string code, string text) => Line.Find(text) ?? (code == Settings.JoinCode ? Settings.JoinAddress : null);

    /// <summary>What to say under the field for the friend's invite while they type. Good: true = Join takes it, false = it never will, null = not complete yet.</summary>
    public (bool? Good, string Text) CodeHint(string typed) =>
        RoomCode.Find(typed) is { } code
            ? code == Settings.HostCode ? (false, L.T("This is your own invite. Ask your friend for theirs."))
            : AddressOf(code, typed) == null ? (null, L.T("No address in it. Your friend needs the newest version, then Copy invite again."))
            : (true, L.T("The invite is complete"))
        : RoomCode.Signs(typed).Length is > 0 and var n ? (null, L.F("{0} of 16 signs", n)) : (null, L.T("The whole message, as your friend sent it"));

    /// <summary>A new own code: the old one stops working for whoever has it.</summary>
    public void NewCode()
    {
        Settings.HostCode = RoomCode.New();
        Settings.FriendHasCode = false;
        Save();
    }

    /// <summary>The text of "Copy invite": the code, and the address of this PC in Line.</summary>
    public string Invite =>
        L.T("Play Crimson Desert with me. Open the launcher, press Join a friend and paste this whole message:") + $" {RoomCode.Format(Settings.HostCode!)} {Line?.Address}";

    /// <summary>The last friend has the invite as it is now. While no network is there the address is as it was.</summary>
    public bool FriendHasInvite => Settings.FriendHasCode && (Line == null || Settings.SentAddress == Line.Address.ToString());

    /// <summary>The friend is in the lobby: remembered for "Play with Mika" next time. Call it as often as you like.</summary>
    public void Met(string friendName)
    {
        var name = Ini.CleanName(friendName);
        bool hasCode = Settings.Host || (Settings.FriendHasCode && name == Settings.FriendName);
        var sent = Settings.Host && Line != null ? Line.Address.ToString() : Settings.SentAddress;
        if (name == Settings.FriendName && hasCode == Settings.FriendHasCode && sent == Settings.SentAddress) return;
        (Settings.FriendName, Settings.FriendHasCode, Settings.SentAddress) = (name, hasCode, sent);
        Save();
    }

    /// <summary>The host's toughness, from the lobby, becomes this player's. False = not one we offer.</summary>
    public bool UseToughness(string value)
    {
        if (!CoopSettings.Toughness.Any(t => t.Value == value)) return false;
        Settings.EnemyHpScale = value;
        Save();
        return true;
    }

    /// <summary>What the lobby tells the friend about this PC.</summary>
    public LobbyInfo Info(bool ready) =>
        new(Name, LauncherVersion, ModVersion, Mod.Id, _seen.Build, PingMs, Settings.ShareStory, Settings.EnemyHpScale, Settings.Voice, ready, GameRun);

    // ------------------------------------------------------------ this PC

    /// <summary>The game's bin64 folder; null = not found, or RefreshAsync has not finished yet.</summary>
    public string? GameFolder => _seen.Bin;
    /// <summary>RefreshAsync has finished once: until then "not found" means nothing.</summary>
    public bool Looked { get; private set; }
    /// <summary>"1.0.0.4090", or "?".</summary>
    public string GameVersion => _seen.Version ?? "?";
    /// <summary>Why the mod does not work with this game version; "" = it does.</summary>
    public string BuildProblem => _seen.BuildProblem ?? "";
    public ModState ModState => _seen.Mod;
    /// <summary>One line about the mod in the game folder.</summary>
    public string ModText => _seen switch
    {
        { Bin: null } => "",
        { Mod: ModState.Installed } => L.F("Mod {0} installed", ModVersion),
        { Mod: ModState.Different } => L.F("Another build of the mod is installed ({0}). Start puts this launcher's {1} in its place.", _seen.Installed?.ToString() ?? "?", ModVersion),
        { Mod: ModState.ForeignLoader } => Mod.ForeignLoaderText,
        { Mod: ModState.Off } => L.T("Mod turned off: the game starts without co-op. Your settings are kept."),
        _ => L.T("Mod not installed (Start installs it)"),
    };
    /// <summary>One line about other mods next to the game; "" = none.</summary>
    public string OtherModsText => _seen.OtherMods;
    /// <summary>A file of another mod for "Show it": the winmm.dll that blocks ours, else the first one found; null = none.</summary>
    public string? OtherModFile => _seen.OtherModFile;
    public GameRun GameRun { get; private set; }

    /// <summary>Why the player can't be ready yet; "" = nothing is in the way. When ModState is Off, ask and call TurnOnAsync.</summary>
    public string StartProblem => Problem(_seen, LobbyCode != null, GameRun == GameRun.Running);

    private static string Problem(Seen seen, bool hasCode, bool running) =>
        seen.Bin == null ? NoGame
        : running ? L.T("Crimson Desert is already open. Close it first.")
        : seen.BuildProblem is { } build ? build
        : seen.Mod == ModState.ForeignLoader ? Mod.ForeignLoaderText
        : seen.Mod == ModState.Off ? L.T("The mod is off. Turn it on first.")
        : !hasCode ? L.T("Paste your friend's invite first.")
        : "";

    private static string NoGame => L.T("Crimson Desert was not found. Pick its folder under This PC.");

    /// <summary>Finds the game if needed and reads the state of game and mod. For when the window opens and each time it comes to the front.</summary>
    public Task RefreshAsync() => Once(() => InFolder(async () =>
    {
        await LookAsync();
        return new(true, "");
    }));

    private async Task LookAsync()
    {
        var (dir, find) = (Settings.GameDir, FindGame);
        (_seen, bool runs, _lines) = await Task.Run(() => (Look(() => (dir == null ? null : Game.BinFolder(dir)) ?? find()), GameRuns(), FindLines()));
        Looked = true;
        // Not forgotten when nothing was found: the drive may only be unplugged.
        if (_seen.Bin is { } bin && bin != dir)
        {
            (Settings.GameDir, Settings.GameDirChosen) = (bin, false);
            Settings.Save();
        }
        if (runs) _ = WatchGameAsync();
        Changed?.Invoke();
    }

    private static Seen Look(Func<string?> folder)
    {
        try
        {
            if (folder() is not { } bin) return new(Bin: null);
            var state = Mod.State(bin);
            var others = OtherMods.Scan(bin, Mod.IsOurLoader);
            var file = others.OrderByDescending(o => state == ModState.ForeignLoader && o.Name == "winmm.dll").Select(o => Path.Combine(bin, o.Name)).FirstOrDefault(File.Exists);
            // A foreign winmm.dll already has its own line (ModText).
            if (state == ModState.ForeignLoader) others.RemoveAll(o => o.Name == "winmm.dll");
            return new(bin, Game.PeTimestamp(Path.Combine(bin, Game.Exe)) ?? 0, Game.FileVersion(bin), Game.BuildProblem(bin),
                       state, Mod.InstalledVersion(bin), OtherMods.Summary(others), file);
        }
        // Files that come and go while we look (a Steam update, a drive pulled out): as good as not found.
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Security.SecurityException) { return new(Bin: null); }
    }

    /// <summary>The player picked the game's folder (its root or bin64).</summary>
    public Task<Outcome> SetGameFolderAsync(string folder) => Once(() => InFolder(async () =>
    {
        if (await Task.Run(() => Game.BinFolder(folder)) is not { } bin) return new(false, L.F("No {0} in that folder or its bin64 folder.", Game.Exe));
        (Settings.GameDir, Settings.GameDirChosen) = (bin, true);
        Settings.Save();
        await LookAsync();
        return new(true, L.T("Game found."));
    }));

    public Task<Outcome> InstallAsync() => PutInAsync(L.T("Mod installed."));

    /// <summary>After TurnOffAsync. Also puts in this launcher's mod if another build was turned off.</summary>
    public Task<Outcome> TurnOnAsync() => PutInAsync(L.T("Mod turned on."));

    private Task<Outcome> PutInAsync(string done, [CallerMemberName] string what = "")
    {
        var ini = BuildIni();
        return Once(() => ChangeIn(bin => done + PutIn(bin, ini)), what);
    }

    /// <summary>A Change that calls PutIn. Did the mod stay? A virus scanner takes such a file away a moment later, and Windows says nothing.</summary>
    private async Task<Outcome> ChangeIn(Func<string, string> work)
    {
        var done = await Change(work);
        return !done.Ok || ModState == ModState.Installed ? done
            : new(false, L.T("The mod was put into the game folder, but something took it away again. That is mostly a virus scanner: allow the mod there, then try again."));
    }

    /// <summary>Takes the mod out; CrimsonTogether.ini and the logs stay.</summary>
    public Task<Outcome> RemoveAsync() => Once(() => Change(bin =>
    {
        Mod.Remove(bin);
        return L.T("Mod removed. Its settings and logs were kept.");
    }));

    /// <summary>The game starts without the mod, to play alone; TurnOnAsync brings it back.</summary>
    public Task<Outcome> TurnOffAsync() => Once(() => Change(bin =>
    {
        Mod.TurnOff(bin);
        return L.T("Mod turned off. The game now starts without it, to play alone.");
    }));

    /// <summary>Puts mod and CrimsonTogether.ini in place and starts this player's game. Host/Join say in which role.</summary>
    public Task<Outcome> StartAsync() => Once(async () =>
    {
        var starting = new Outcome(true, L.T("Starting the game. You meet once you are both in the world."));
        // The second click of a double click may come after the first one is done. Later it is meant: Steam may have asked something.
        // A game that has closed again already (a crash while loading) is not starting: then it is meant at once.
        if (GameRun == GameRun.Starting && _sinceLaunch?.Elapsed < LaunchAgainAfter) return starting;
        var (ini, hasCode) = (BuildIni(), LobbyCode != null);
        var done = await ChangeIn(bin =>
        {
            // Looked at again: Steam or the player may have changed something since the last look.
            if (Problem(Look(() => Game.BinFolder(bin)), hasCode, GameRuns()) is { Length: > 0 } problem) throw new InvalidOperationException(problem);
            var said = starting.Text + PutIn(bin, ini);
            // Tells the mod this start is for co-op; a start from Steam alone finds no fresh one and keeps its panel away.
            File.WriteAllText(Path.Combine(bin, "CrimsonTogether_launched.txt"), "");
            return said;
        });
        if (!done.Ok) return done;
        try { Run(new ProcessStartInfo(Game.LaunchUrl) { UseShellExecute = true }); }
        catch (Exception e) { return new(false, L.F("Couldn't start the game ({0}).", e.Message)); }
        _sinceLaunch = Stopwatch.StartNew();
        // Said here: the watcher may not have seen yet that the game before this one was closed, and would take that for this one's end.
        GameRun = GameRun.Starting;
        Changed?.Invoke();
        _ = WatchGameAsync();
        return done;
    });

    private string BuildIni()
    {
        // Nobody's invite yet (Install before the first evening): as host, whose code always exists. The next Start writes the role anew.
        bool host = Settings.Host || LobbyCode == null;
        return CoopSettings.Apply(Ini.Build(host, Settings.Name, RelayOf(host), (host ? Settings.HostCode : Settings.JoinCode)!), Settings);
    }

    /// <summary>
    /// CrimsonTogether.ini and the carried mod into the game folder. Always both, CrimsonTogether.ini first: without ours the mod makes its own, in
    /// which it updates itself from the official site and sends its log. Returns " what else the player should know" or "".
    /// </summary>
    private static string PutIn(string bin, string built)
    {
        var ini = Path.Combine(bin, "CrimsonTogether.ini");
        if (File.Exists(ini) && !File.Exists(ini + ".before-launcher")) File.Copy(ini, ini + ".before-launcher");
        // The player's own choices survive: the ban list etc. from the old CrimsonTogether.ini, then CrimsonTogether.user.ini.
        var userIni = Path.Combine(bin, "CrimsonTogether.user.ini");
        var text = Ini.Merge(built, File.Exists(ini) ? File.ReadAllText(ini) : null, File.Exists(userIni) ? File.ReadAllText(userIni) : null);
        Mod.Write(ini, new System.Text.UTF8Encoding(false).GetBytes(text));
        // Before ours goes in: it throws if the other co-op mod cannot be switched off, and then nothing starts.
        var dups = Mod.SwitchOffDuplicates(bin);
        if (Mod.State(bin) != ModState.Installed) Mod.Install(bin);
        return dups.Count == 0 ? "" : " " + L.F("Another co-op mod ({0}) was in the game folder. It is switched off now.", string.Join(", ", dups));
    }

    // shortcut: asks Windows every 2 s while the game starts or runs, wait on the process itself if that ever costs anything
    private async Task WatchGameAsync()
    {
        if (_watching) return;
        _watching = true;
        while (true)
        {
            var now = await Task.Run(GameRuns) ? GameRun.Running
                : GameRun != GameRun.Running && _sinceLaunch?.Elapsed < GameStartsWithin ? GameRun.Starting : GameRun.Closed;
            bool news = now != GameRun;
            GameRun = now;
            if (now == GameRun.Closed) _watching = false;
            if (news) Changed?.Invoke();
            if (now == GameRun.Closed) return;
            await Task.Delay(GameCheckEvery);
        }
    }

    // ------------------------------------------------------------ the connection

    private IReadOnlyList<Line> _lines = [];
    private bool _sameHome;

    /// <summary>
    /// The network that leads to the friend; null = none. For a guest it is the one the invite's address lies in, for a host the best
    /// one to be reached in. Every PC has a home network, so it counts only once the player has said that the friend is there too.
    /// </summary>
    public Line? Line => _lines.FirstOrDefault(l => !Settings.Host && Settings.JoinAddress is { } friend ? l.Reaches(friend) : l.Kind != LineKind.Home || _sameHome);

    /// <summary>"We are in the same home". Not saved: on another evening the VPN may be off, and the friend elsewhere cannot use a home address.</summary>
    public void SameHome()
    {
        _sameHome = true;
        Changed?.Invoke();
    }

    /// <summary>Where lobby and game of this PC meet the friend's: at the relay on the host's PC. "host:port".</summary>
    public string Relay => RelayOf(Settings.Host);

    private string RelayOf(bool host) => RelayAt ?? $"{(host ? "127.0.0.1" : Settings.JoinAddress)}:{OwnRelay.Port}";

    /// <summary>Why the relay does not run on this PC; "" = it does, or was not needed yet.</summary>
    public string RelayProblem { get; private set; } = "";

    /// <summary>Windows' firewall lets nobody reach this PC's relay.</summary>
    public bool FirewallBlocks { get; private set; }

    /// <summary>For the host: the relay runs afterwards, or RelayProblem says why not.</summary>
    public Task<Outcome> OpenRelayAsync() => Once(async () =>
    {
        RelayProblem = OwnRelay is { } own ? await Task.Run(own.OpenAsync) : "";
        Changed?.Invoke();
        return new(RelayProblem == "", RelayProblem);
    });

    /// <summary>The launcher closes. A game that runs keeps the relay: the friend's game is connected through it.</summary>
    public void Close()
    {
        if (GameRun == GameRun.Closed && !GameRuns()) OwnRelay?.Stop();
    }

    /// <summary>Has a VPN come or gone, does the firewall refuse?</summary>
    public Task LookForLineAsync() => Once(async () =>
    {
        var (lines, blocks) = await Task.Run(() => (FindLines(), Settings.Host && OwnRelay.IsBlocked()));
        if (!lines.SequenceEqual(_lines) || blocks != FirewallBlocks)
        {
            (_lines, FirewallBlocks) = (lines, blocks);
            Changed?.Invoke();
        }
        return new(true, "");
    });

    /// <summary>From this PC to the friend's and back; null = not measured yet, or no answer. The guest measures it, the host has it from there (Shell.Hear).</summary>
    public int? PingMs { get; internal set; }
    /// <summary>PingAsync has finished since the lobby was opened: until then no PingMs means nothing.</summary>
    public bool Pinged { get; internal set; }
    public bool ConnectionGood => PingMs is { } ms ? ms <= LobbyChecks.GoodPingMs : !Pinged && Line != null;
    public string ConnectionText =>
        PingMs is { } ms ? (ConnectionGood ? L.T("Connection good") : L.F("Connection slow ({0} ms)", ms))
        : Pinged ? L.T("The friend's PC does not answer")
        : !Looked ? L.T("Checking the connection")
        : Line is { } line ? L.F("{0} found", line.Name) : L.T("No network with your friend yet");

    /// <summary>For the guest.</summary>
    public Task PingAsync() => Once(async () =>
    {
        var relay = Relay;
        PingMs = await Task.Run(() => Ping(relay));  // on the window's thread its drawing would count as delay
        Pinged = true;
        Changed?.Invoke();
        return new(PingMs != null, ConnectionText);
    });

    /// <summary>For the diagnosis: what the way to the friend looks like from here.</summary>
    private async Task<string> DescribeLineAsync()
    {
        int? ms = Settings.Host || Line != null ? await Ping(Relay) : null;  // without the network the address is a stranger's
        return $"Connection: {(Settings.Host ? "host" : "guest")}, networks: {(_lines.Count == 0 ? "none" : string.Join(", ", _lines.Select(l => l.Name)))}, "
            + $"relay on {(Settings.Host ? "this PC" : "the host's PC")}: {(ms != null ? $"answers in {ms} ms" : "no answer")}{(RelayProblem == "" ? "" : $" ({RelayProblem})")}, "
            + $"firewall: {(FirewallBlocks ? "blocks it" : "no block found")}";
    }

    // ------------------------------------------------------------ help

    /// <summary>A zip on the Desktop with logs, settings and versions, names and addresses taken out; Explorer shows it.</summary>
    public Task<Outcome> MakeDiagnoseZipAsync() => MakeDiagnoseZipAsync(Diagnose.DefaultZipPath());

    internal Task<Outcome> MakeDiagnoseZipAsync(string path) => Once(async () =>
    {
        var (bin, name, line) = (GameFolder, Name, await DescribeLineAsync());
        try { await Task.Run(() => Diagnose.Build(path, bin, name, LauncherVersion, connection: line)); }
        catch (Exception e) { return new(false, L.F("Couldn't make the zip ({0}).", e.Message)); }
        ShowInExplorer(path);
        return new(true, L.T("The zip is on your Desktop. Send it to your friend, with what happened."));
    });

    // Where the mod copies the game's saves at the first co-op connection of a session (it keeps the newest 5 and the one from before sharing).
    // The mod makes them, so they exist however the game was started; the launcher only shows the folder.
    public static string SaveBackupFolder { get; } =
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Pearl Abyss", "CD", "save_crimson_together_backups");

    public Outcome OpenBackups()
    {
        // Never created here: an empty folder would only suggest backups that don't exist.
        if (!Directory.Exists(SaveBackupFolder)) return new(false, L.T("No backups yet. The mod makes one when you meet another player."));
        return Open(SaveBackupFolder);
    }

    /// <summary>Opens a page or a folder; for the Url constants above.</summary>
    public Outcome Open(string url) => TryRun(new ProcessStartInfo(url) { UseShellExecute = true }, url);

    /// <summary>Windows' own list of what may be reached from the network; the player ticks the boxes there.</summary>
    public Outcome OpenFirewall() => TryRun(new ProcessStartInfo("control.exe", "/name Microsoft.WindowsFirewall /page pageConfigureApps") { UseShellExecute = true }, L.T("the Windows firewall"));

    /// <summary>"Show the file": this launcher's own exe in Explorer, to send it to the friend.</summary>
    public Outcome ShowLauncherFile() => ShowInExplorer(Environment.ProcessPath!);

    /// <summary>"Show it": OtherModFile in the game folder.</summary>
    public Outcome ShowOtherMod() => ShowInExplorer(OtherModFile!);

    private Outcome ShowInExplorer(string file) => TryRun(new ProcessStartInfo("explorer.exe", $"/select,\"{file}\""), file);

    private Outcome TryRun(ProcessStartInfo what, string name)
    {
        try { Run(what); return new(true, ""); }
        catch (Exception e) { return new(false, L.F("Couldn't open {0} ({1}).", name, e.Message)); }
    }

    // ------------------------------------------------------------ one thing at a time

    private Task<Outcome> Once(Func<Task<Outcome>> work, [CallerMemberName] string what = "") =>
        _running.TryGetValue(what, out var running) && !running.IsCompleted ? running : _running[what] = work();

    /// <summary>One look or change in the game folder after the other, so that the last look is always the newest.</summary>
    private async Task<Outcome> InFolder(Func<Task<Outcome>> work)
    {
        await _folder.WaitAsync();
        try { return await work(); }
        catch (InvalidOperationException e) { return new(false, e.Message); }  // our own words
        catch (Exception e) { return new(false, L.F("The game folder could not be read or changed ({0}).", e.Message)); }
        finally { _folder.Release(); }
    }

    /// <summary>Changes the game folder off the window's thread, then looks at it again; what `work` throws is for the player.</summary>
    private Task<Outcome> Change(Func<string, string> work) => InFolder(async () =>
    {
        if (GameFolder is not { } bin) return new(false, NoGame);
        try { return new(true, await Task.Run(() => work(bin))); }
        finally { await LookAsync(); }
    });
}
