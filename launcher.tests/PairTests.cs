// Whole evenings of two launchers (Shell, Model and Lobby as in the window) against the real relay program on 127.0.0.1: what both
// screens say, whose game starts, and the CrimsonTogether.ini each game gets. Real times; all evenings at once.
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Text.Json;
using Cdmp.Launcher;

internal static class PairTests
{
    /// <summary>A line that is down longer than the relay keeps a place (15 s); CRIMSON_TOGETHER_LONG_CUT=60 for the whole minute.</summary>
    private static readonly int LongCutMs = 1000 * int.Parse(Environment.GetEnvironmentVariable("CRIMSON_TOGETHER_LONG_CUT") ?? "18");

    public static void Run(Action<bool, string> check)
    {
        var exe = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, @"..\..\..\..\..\build\bin\RelWithDebInfo\CrimsonTogetherRelay.exe"));
        if (!File.Exists(exe))
        {
            Console.WriteLine($"skipped: two launchers against the real relay (no {exe})");
            return;
        }
        async Task Safe(string name, Func<Evening, Task> scenario)
        {
            using var evening = new Evening(exe, (ok, what) => check(ok, $"pair: {name}: {what}"));
            try { await scenario(evening); }
            catch (Exception e) { check(false, $"pair: {name}: {e}"); }
        }
        ModelTests.OnWindowThread(() => Task.WhenAll(
            Safe("two evenings", TwoEvenings), Safe("one shares", OneShares), Safe("change while away", ChangeWhileAway),
            Safe("cut", Cut), Safe("cut while counting", CutWhileCounting), Safe("game crashed", GameCrashed), Safe("one does not start", OneDoesNotStart),
            Safe("alone first", AloneFirst), Safe("new code", NewCode), Safe("other game", OtherGame), Safe("crash", LauncherCrash),
            Safe("700 ms before zero", e => LastSecond(e, 700)), Safe("100 ms before zero", e => LastSecond(e, 100)), Safe("at zero", e => LastSecond(e, 0)),
            Safe("relay restarted", RelayRestarted)));
    }

    // ------------------------------------------------------------ evenings

    private static async Task TwoEvenings(Evening e)
    {
        var (rowan, mika) = (await e.Open("Rowan"), await e.Open("Mika"));
        rowan.Settings.ShareStory = mika.Settings.ShareStory = true;
        rowan.Model.Save();
        mika.Model.Save();
        // The friend is first and waits; the whole invite is pasted.
        e.Check(mika.Shell.JoinLobby(rowan.Model.Invite), "the invite is taken");
        await e.Until(() => mika.Shell.LobbyState == LobbyState.Waiting, "a guest that comes first waits");
        rowan.Shell.OpenLobby();
        await e.Met(rowan, mika);
        await e.StartBoth(rowan, mika);
        e.SameRoom(rowan, mika, "1", "1");
        e.Check(rowan.Model.GameRun != GameRun.Closed && mika.Model.GameRun != GameRun.Closed, "both games run");
        rowan.GameRuns = mika.GameRuns = false;
        await e.Until(() => rowan.Shell.Screen == Screen.Here && mika.Shell.PlayScreen is not (Screen.Playing or Screen.PlayingAlone) && !rowan.Shell.Ready && !mika.Shell.Ready,
            "back in the lobby after the game, not ready");

        // The next evening: both launchers were closed, nobody sends a code, the host is late.
        (rowan, mika) = (await e.Reopen(rowan), await e.Reopen(mika));
        e.Check(rowan.Shell.IsHost && !mika.Shell.IsHost && rowan.Shell.FriendName == "Mika" && mika.Shell.FriendName == "Rowan", "each knows the role and the friend");
        e.Check(mika.Shell.JoinLobby(), "no code is needed");
        await e.Until(() => mika.Shell.LobbyState == LobbyState.Waiting, "second evening: the guest waits");
        rowan.Shell.OpenLobby();
        await e.Met(rowan, mika);
        await e.StartBoth(rowan, mika);
        e.SameRoom(rowan, mika, "1", "1");
        rowan.GameRuns = mika.GameRuns = false;

        // The other one hosts: roles and room change on both.
        rowan.Shell.Leave();
        mika.Shell.Leave();
        await e.Until(() => rowan.Model.GameRun == GameRun.Closed && mika.Model.GameRun == GameRun.Closed, "games closed");
        mika.Shell.OpenLobby();
        e.Check(rowan.Shell.JoinLobby(mika.Model.Invite), "the other invite is taken");
        await e.Met(mika, rowan);
        await e.StartBoth(mika, rowan);
        e.SameRoom(mika, rowan, "1", "1");
    }

    private static async Task OneShares(Evening e)
    {
        var (rowan, mika) = await e.Pair();
        await e.Ready(rowan, mika);
        mika.Settings.ShareStory = true;
        mika.Model.Save();
        await e.Until(() => !rowan.Shell.Ready && !mika.Shell.Ready && rowan.Shell.Friend is { ShareStory: true, Ready: false }, "a tick takes ready back on both");
        e.Check(!rowan.Shell.StartTogether(), "no start after a change");
        e.Check(!rowan.Shell.Checks[(int)CheckKind.Quests].Fine && !mika.Shell.Checks[(int)CheckKind.Quests].Fine, "both see that only one shares");
        await e.StartBoth(rowan, mika);
        e.SameRoom(rowan, mika, "0", "1");  // the mod shares only when both say 1 (src/common/share_gate.h)
    }

    // Whoever pressed ready agreed to what the friend had then.
    private static async Task ChangeWhileAway(Evening e)
    {
        var (rowan, mika) = await e.Pair();
        await e.Ready(rowan, mika);
        mika.Cable.Cut = true;
        await e.Until(() => rowan.Shell.Friend == null && mika.Shell.Friend == null, "both see that the line is gone", 12000);
        mika.Settings.ShareStory = true;
        mika.Model.Save();
        mika.Cable.Cut = false;
        await e.Until(() => rowan.Shell.Friend is { ShareStory: true } && mika.Shell.Friend != null, "both are back", 12000);
        await Task.Delay(300);
        e.Check(!rowan.Shell.Ready && !mika.Shell.Ready, $"a change while the line was gone takes ready back ({rowan.Shell.Ready}, {mika.Shell.Ready})");
        e.Check(!rowan.Shell.StartTogether(), "no start with a setting nobody has seen");

        // The same when the friend goes out and comes back with another choice.
        await e.Ready(rowan, mika);
        mika.Shell.Leave();
        await e.Until(() => rowan.Shell.Friend == null, "the friend left");
        mika.Settings.ShareStory = false;
        mika.Shell.JoinLobby();
        await e.Until(() => rowan.Shell.Friend != null && mika.Shell.Friend != null, "back with another choice");
        await Task.Delay(300);
        e.Check(!rowan.Shell.Ready, "ready was for what the friend had before");
        // Nothing changed: ready stays.
        await e.Ready(rowan, mika);
        mika.Shell.Leave();
        await e.Until(() => rowan.Shell.Friend == null, "the friend left again");
        mika.Shell.JoinLobby();
        await e.Until(() => rowan.Shell.Friend != null && mika.Shell.Friend != null, "back with the same");
        e.Check(rowan.Shell.Ready, "ready stays when nothing changed");
    }

    private static async Task Cut(Evening e)
    {
        var (rowan, mika) = await e.Pair();
        foreach (int ms in new[] { 3000, 10000, LongCutMs })
        {
            rowan.Cable.Cut = true;
            await Task.Delay(ms);
            if (ms > 9000) e.Check(rowan.Shell is { Friend: null, LobbyState: LobbyState.NoAnswer } && mika.Shell is { Friend: null, LobbyState: LobbyState.Waiting }, $"cut for {ms} ms: both know ({rowan.Shell.LobbyState}, {mika.Shell.LobbyState})");
            rowan.Cable.Cut = false;
            await e.Until(() => rowan.Shell is { LobbyState: LobbyState.Together } && mika.Shell is { LobbyState: LobbyState.Together }, $"together again after {ms} ms", 12000);
        }
        await e.StartBoth(rowan, mika);
    }

    private static async Task CutWhileCounting(Evening e)
    {
        var (rowan, mika) = await e.Pair();
        await e.Ready(rowan, mika);
        e.Check(rowan.Shell.StartTogether(), "counting");
        await Task.Delay(1500);
        mika.Cable.Cut = true;
        await Task.Delay(8000);  // over zero and what the host waits after it
        e.Check(rowan.Starts + mika.Starts == 0, $"nobody starts without the other ({rowan.Starts}, {mika.Starts})");
        e.Check(rowan.Shell.Seconds == null && mika.Shell.Seconds == null, "no countdown is left on a screen");
        mika.Cable.Cut = false;
        await e.Until(() => rowan.Shell.Friend != null && mika.Shell.Friend != null, "back", 12000);
        await e.StartBoth(rowan, mika);
    }

    // A game that ends right after its start (a crash while loading): the next start is meant, however soon it comes.
    private static async Task GameCrashed(Evening e)
    {
        var (rowan, mika) = await e.Pair();
        await e.StartBoth(rowan, mika);
        mika.GameRuns = false;
        await e.Until(() => mika.Model.GameRun == GameRun.Closed && rowan.Shell.Friend is { Game: GameRun.Closed }, "both launchers see the closed game");
        e.Check(rowan.Shell.PlayScreen == Screen.Playing, "the other one still plays");
        await mika.Shell.StartAloneAsync();
        e.Check(mika.Starts == 2 && mika.Shell.Dialog == null, $"the game starts again at once ({mika.Starts} starts)");
        await e.Until(() => mika.Model.GameRun == GameRun.Running && rowan.Shell.Friend is { Game: GameRun.Running }, "both play again");
        e.SameRoom(rowan, mika, "0", "0");
        e.Check(rowan.Starts == 1, "the other game was left alone");

        // Both crash: once more through the countdown.
        rowan.GameRuns = mika.GameRuns = false;
        await e.Until(() => rowan.Shell.PlayScreen == Screen.Here && mika.Model.GameRun == GameRun.Closed, "both are back");
        await e.StartBoth(rowan, mika);
    }

    private static async Task OneDoesNotStart(Evening e)
    {
        var (rowan, mika) = await e.Pair();
        mika.Broken = true;
        await e.Ready(rowan, mika);
        rowan.Shell.StartTogether();
        await e.Until(() => rowan.Model.GameRun == GameRun.Running && mika.Shell.Dialog != null, "the one whose game did not start is told", 8000);
        await e.Until(() => mika.Shell.Friend is { Game: GameRun.Running } && rowan.Shell.Friend is { Game: GameRun.Closed }, "each sees how it is with the other");
        e.Check(mika.Shell.PlayScreen is not (Screen.Playing or Screen.PlayingAlone), "no word of a game that does not run");
        mika.Broken = false;
        await mika.Shell.StartAloneAsync();
        await e.Until(() => mika.Model.GameRun == GameRun.Running && rowan.Shell.Friend is { Game: GameRun.Running }, "and can start it after all");
        e.SameRoom(rowan, mika, "0", "0");
    }

    private static async Task AloneFirst(Evening e)
    {
        var (rowan, mika) = (await e.Open("Rowan"), await e.Open("Mika"));
        rowan.Shell.OpenLobby();
        await e.Until(() => rowan.Shell.LobbyState == LobbyState.Waiting, "the lobby is open");
        await rowan.Shell.StartAloneAsync();
        await e.Until(() => rowan.Shell.Screen == Screen.PlayingAlone && rowan.Model.GameRun == GameRun.Running, "plays alone and says so");
        mika.Shell.JoinLobby(rowan.Model.Invite);
        await e.Until(() => mika.Shell.Friend is { Game: GameRun.Running } && rowan.Shell.Friend != null, "the late friend sees that the game runs");
        await mika.Shell.ReadyAsync();
        await Task.Delay(300);
        e.Check(!rowan.Shell.StartTogether() && rowan.Starts == 1, "no second start of the running game");
        await mika.Shell.StartAloneAsync();
        await e.Until(() => mika.Model.GameRun == GameRun.Running, "the late friend starts too");
        e.SameRoom(rowan, mika, "0", "0");
    }

    private static async Task NewCode(Evening e)
    {
        var (rowan, mika) = await e.Pair();
        await e.Ready(rowan, mika);
        rowan.Shell.NewCode();
        await e.Until(() => mika.Shell is { Friend: null, LobbyState: LobbyState.Waiting } && rowan.Shell is { LobbyState: LobbyState.Waiting, Ready: false }, "both are alone after a new code");
        await Task.Delay(1000);
        e.Check(mika.Shell.Friend == null && rowan.Shell.Friend == null, "the old code leads nowhere");
        mika.Shell.Leave();
        mika.Shell.JoinLobby(rowan.Model.Invite);
        await e.Met(rowan, mika);
        await e.StartBoth(rowan, mika);
        e.SameRoom(rowan, mika, "0", "0");
    }

    private static async Task OtherGame(Evening e)
    {
        var (rowan, mika) = (await e.Open("Rowan"), await e.Open("Mika", Game.SupportedPeTimestamp - 1000));
        rowan.Shell.OpenLobby();
        mika.Shell.JoinLobby(rowan.Model.Invite);
        await e.Until(() => rowan.Shell.Screen == Screen.Problem && mika.Shell.Screen == Screen.Problem, "both see that the games differ");
        await rowan.Shell.ReadyAsync();
        await mika.Shell.ReadyAsync();
        e.Check(!rowan.Shell.Ready && !mika.Shell.Ready && !rowan.Shell.StartTogether(), "nobody can be ready");
        mika.UpdateGame(Game.SupportedPeTimestamp);
        await mika.Model.RefreshAsync();
        await e.Until(() => rowan.Shell.Screen == Screen.Here && mika.Shell.PlayScreen != Screen.Problem, "good on both after the update");
        await e.StartBoth(rowan, mika);
    }

    private static async Task LauncherCrash(Evening e)
    {
        var (rowan, mika) = await e.Pair();
        await e.Ready(rowan, mika);
        foreach (var guest in new[] { true, false })
        {
            var gone = guest ? mika : rowan;
            gone.Cable.Cut = true;  // no goodbye
            var back = await e.Reopen(gone);
            if (guest) { mika = back; mika.Shell.JoinLobby(); }
            else { rowan = back; rowan.Shell.OpenLobby(); }
            await e.Until(() => rowan.Shell.Friend != null && mika.Shell.Friend != null && !back.Shell.Ready && (guest ? rowan : mika).Shell.Friend is { Ready: false }, $"{(guest ? "guest" : "host")} back after a crash", 20000);
            e.Check(!rowan.Shell.StartTogether(), "a restarted launcher is not ready");
            await e.Ready(rowan, mika);
        }
        // A launcher that dies while it counts: the other game does not start alone.
        rowan.Shell.StartTogether();
        await Task.Delay(1000);
        mika.Shell.Dispose();
        await e.Until(() => rowan.Shell is { Seconds: null, Friend: null }, "the countdown ends when the friend closes the launcher");
        await Task.Delay(5000);
        e.Check(rowan.Starts == 0 && mika.Starts == 0, "nobody starts alone");
    }

    private static async Task LastSecond(Evening e, int left)
    {
        var (rowan, mika) = await e.Pair();
        await e.Ready(rowan, mika);
        foreach (var who in new[] { "host", "guest", "both" })
        {
            int before = rowan.Starts + mika.Starts;
            bool counts = false;  // after a stop it may take a moment until the host knows that both are ready once more
            await e.Until(() => counts || (counts = rowan.Shell.StartTogether()), $"{who}: counting");
            rowan.Shell.StartTogether();  // a double click
            await Task.Delay(5000 - left);
            if (who != "guest") rowan.Shell.StopCountdown();
            if (who != "host") mika.Shell.StopCountdown();
            await Task.Delay(1500);
            int started = rowan.Starts + mika.Starts - before;
            e.Check(started is 0 or 2, $"{who} stops: both or nobody ({started})");
            if (started == 0)
                e.Check(rowan.Shell.Screen == Screen.Ready && mika.Shell.Screen == Screen.Ready, $"{who}: back to both ready ({rowan.Shell.Screen}, {mika.Shell.Screen})");
            else
            {
                rowan.GameRuns = mika.GameRuns = false;
                await e.Until(() => rowan.Model.GameRun == GameRun.Closed && mika.Model.GameRun == GameRun.Closed, "games closed");
                await e.Ready(rowan, mika);
            }
        }
    }

    private static async Task RelayRestarted(Evening e)
    {
        var (rowan, mika) = await e.Pair();
        await e.Ready(rowan, mika);
        e.StopRelay();
        await Task.Delay(10000);
        e.Check(rowan.Shell is { Friend: null, LobbyState: LobbyState.NoAnswer } && mika.Shell is { Friend: null, LobbyState: LobbyState.NoAnswer }, "both say that the connection is gone");
        e.StartRelay();
        await e.Until(() => rowan.Shell.Friend != null && mika.Shell.Friend != null, "back after the relay", 15000);
        await e.StartBoth(rowan, mika);
    }

    // ------------------------------------------------------------ the two PCs

    /// <summary>One PC: its settings, its game folder, its line to the relay.</summary>
    private sealed class Side
    {
        public required Settings Settings;
        public required string Bin;
        public required Cable Cable;
        public Shell Shell = null!;
        public Model Model => Shell.Model;
        public bool GameRuns, Broken;
        public int Starts;

        public async Task OpenAsync()
        {
            var model = new Model(Settings)
            {
                FindLines = () => [Scene.Vpn], OwnRelay = null, RelayAt = Cable.Address,  // the line through the VPN
                FindGame = () => Bin, GameRuns = () => GameRuns, GameCheckEvery = TimeSpan.FromMilliseconds(50),
                Run = _ =>
                {
                    if (Broken) throw new InvalidOperationException("no Steam");
                    Starts++;
                    GameRuns = true;
                },
            };
            Shell = new Shell(model, new DiscordStatus("", ""));
            await model.RefreshAsync();
        }

        public void UpdateGame(uint build)
        {
            var exe = Path.Combine(Bin, Game.Exe);
            var bytes = File.ReadAllBytes(exe);
            BitConverter.GetBytes(build).CopyTo(bytes, BitConverter.ToInt32(bytes, 0x3C) + 8);
            File.WriteAllBytes(exe, bytes);
        }

        public string? Ini(string section, string key) => Cdmp.Launcher.Ini.Get(File.ReadAllText(Path.Combine(Bin, "CrimsonTogether.ini")), section, key);
    }

    private sealed class Evening : IDisposable
    {
        private static int _made;
        private readonly string _exe;
        private readonly int _port;
        private readonly List<Side> _sides = [];
        private Process _relay = null!;
        public readonly Action<bool, string> Check;

        public Evening(string exe, Action<bool, string> check)
        {
            using (var free = new UdpClient(new IPEndPoint(IPAddress.Loopback, 0))) _port = ((IPEndPoint)free.Client.LocalEndPoint!).Port;
            (_exe, Check) = (exe, check);
            StartRelay();
        }

        public void StartRelay() => _relay = Process.Start(new ProcessStartInfo(_exe, $"--port {_port} --loopback --quiet") { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true })!;

        public void StopRelay()
        {
            _relay.Kill();
            _relay.WaitForExit();
            _relay.Dispose();
        }

        public Task<Side> Open(string name, uint build = Game.SupportedPeTimestamp)
        {
            var side = new Side { Bin = Shots.FakeGame($"{name} {Interlocked.Increment(ref _made)}"), Cable = new Cable(_port), Settings = new Settings { Name = name, HostCode = RoomCode.New() } };
            if (build != Game.SupportedPeTimestamp) side.UpdateGame(build);
            return Open(side);
        }

        /// <summary>The launcher closed (its line cut before: crashed) and opened again: what it remembers is what it has saved.</summary>
        public Task<Side> Reopen(Side old)
        {
            old.Shell.Dispose();
            old.GameRuns = false;
            return Open(new Side { Bin = old.Bin, Cable = new Cable(_port), Settings = JsonSerializer.Deserialize<Settings>(JsonSerializer.Serialize(old.Settings))! });
        }

        private async Task<Side> Open(Side side)
        {
            side.Settings.ToldFirewall = true;
            _sides.Add(side);
            await side.OpenAsync();
            return side;
        }

        public async Task<(Side Host, Side Guest)> Pair()
        {
            var (rowan, mika) = (await Open("Rowan"), await Open("Mika"));
            rowan.Shell.OpenLobby();
            mika.Shell.JoinLobby(rowan.Model.Invite);
            await Met(rowan, mika);
            return (rowan, mika);
        }

        public async Task Until(Func<bool> so, string what, int ms = 5000)
        {
            for (var clock = Stopwatch.StartNew(); clock.ElapsedMilliseconds < ms && !so();) await Task.Delay(20);
            if (!so())
                Check(false, $"{what} | " + string.Join(" | ", _sides.TakeLast(2).Select(s => $"{s.Settings.Name}: {s.Shell.Screen}, {s.Shell.LobbyState}, ready {s.Shell.Ready}, friend {s.Shell.Friend}, game {s.Model.GameRun}, {s.Starts} starts")));
        }

        public async Task Met(Side host, Side guest)
        {
            await Until(() => host.Shell.Friend != null && guest.Shell.Friend != null, "they meet");
            Check(host.Shell.FriendName == guest.Model.Name && guest.Shell.FriendName == host.Model.Name, "they know each other's names");
        }

        public async Task Ready(Side host, Side guest)
        {
            await Task.WhenAll(host.Shell.ReadyAsync(), guest.Shell.ReadyAsync());  // both at once
            await Until(() => host.Shell.Screen == Screen.Ready && guest.Shell.Screen == Screen.Ready, "both ready");
        }

        public async Task StartBoth(Side host, Side guest)
        {
            var (h, g) = (host.Starts, guest.Starts);
            await Ready(host, guest);
            Check(host.Shell.StartTogether(), "the host starts");
            await Until(() => host.Starts == h + 1 && guest.Starts == g + 1, $"both games start (had {h} and {g})", 8500);
            await Until(() => host.Shell.Friend is { Game: GameRun.Running, Ready: false } && guest.Shell.Friend is { Game: GameRun.Running, Ready: false }, "each sees the other in the game");
        }

        /// <summary>What src/mod/config.cpp reads leads both games into the same room, one as host and one as guest.</summary>
        public void SameRoom(Side host, Side guest, string hostShares, string guestShares)
        {
            Check((host.Ini("net", "role"), guest.Ini("net", "role")) == ("host", "guest"), "CrimsonTogether.ini: opposite roles");
            Check(host.Ini("relay", "room") is { Length: 19 } room && room == guest.Ini("relay", "room"), "CrimsonTogether.ini: the same room");
            foreach (var s in new[] { host, guest })
                Check(s.Ini("net", "transport") == "relay" && s.Ini("net", "enabled") is null or "1" && s.Ini("coop", "enabled") == "1" && s.Ini("relay", "server") == s.Cable.Address,
                    $"CrimsonTogether.ini: {s.Settings.Name} goes through the relay of the lobby");
            Check((host.Ini("coop", "share_story"), guest.Ini("coop", "share_story")) == (hostShares, guestShares), "CrimsonTogether.ini: share_story as ticked");
            Check(host.Ini("coop", "enemy_hp_scale") == guest.Ini("coop", "enemy_hp_scale"), "CrimsonTogether.ini: the same toughness");
            Check(host.Ini("coop", "save_backup") != "0" && guest.Ini("coop", "save_backup") != "0", "CrimsonTogether.ini: saves are backed up");
        }

        public void Dispose()
        {
            foreach (var s in _sides)
            {
                s.GameRuns = false;  // so its watcher ends
                s.Shell?.Dispose();
                s.Cable.Dispose();
            }
            StopRelay();
        }
    }

    /// <summary>The line of one PC to the relay, which can be cut. Each socket of the PC gets one of its own at the relay, as behind a router.</summary>
    private sealed class Cable : IDisposable
    {
        private readonly UdpClient _pc = new(new IPEndPoint(IPAddress.Loopback, 0));
        private readonly Dictionary<IPEndPoint, UdpClient> _out = [];
        private readonly int _relay;
        public volatile bool Cut;
        public string Address => "127.0.0.1:" + ((IPEndPoint)_pc.Client.LocalEndPoint!).Port;

        public Cable(int relay)
        {
            _relay = relay;
            _ = PumpAsync(_pc, d =>
            {
                if (!_out.TryGetValue(d.RemoteEndPoint, out var way))
                {
                    _out[d.RemoteEndPoint] = way = Quiet(new UdpClient(new IPEndPoint(IPAddress.Loopback, 0)));
                    _ = PumpAsync(way, back => _pc.Send(back.Buffer, d.RemoteEndPoint));
                }
                way.Send(d.Buffer, new IPEndPoint(IPAddress.Loopback, _relay));
            });
            Quiet(_pc);
        }

        // Windows otherwise ends the socket's next Receive when nobody listens at the other end (SIO_UDP_CONNRESET).
        private static UdpClient Quiet(UdpClient u)
        {
            u.Client.IOControl(-1744830452, [0], null);
            return u;
        }

        private Task PumpAsync(UdpClient from, Action<UdpReceiveResult> pass) => Task.Run(async () =>
        {
            try
            {
                while (true)
                {
                    var d = await from.ReceiveAsync();
                    if (Cut) continue;
                    try { pass(d); }
                    catch (SocketException) { }
                }
            }
            catch (Exception e) when (e is SocketException or ObjectDisposedException) { }
        });

        public void Dispose()
        {
            _pc.Dispose();
            foreach (var u in _out.Values.ToArray()) u.Dispose();
        }
    }
}
