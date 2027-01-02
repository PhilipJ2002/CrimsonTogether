// The lobby (launcher/Lobby.cs) against a stand-in relay with a line as bad as wanted, and once against the real relay
// program. Real times, everything on 127.0.0.1, all scenarios at once so that they take as long as the longest one.
using System.Collections.Concurrent;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using Cdmp.Launcher;

internal static class LobbyTests
{
    public static void Run(Action<bool, string> check)
    {
        var gate = new object();
        void Check(bool ok, string what) { lock (gate) check(ok, "lobby: " + what); }
        async Task Safe(string name, Func<Action<bool, string>, Task> scenario)
        {
            try { await scenario((ok, what) => Check(ok, $"{name}: {what}")); }
            catch (Exception e) { Check(false, $"{name}: {e}"); }
        }
        Task.WhenAll(
            Safe("meeting", Meeting), Safe("countdown", Countdown), Safe("stopping", Stopping), Safe("bad line", BadLine),
            Safe("line cut", LineCut), Safe("late start", LateStart), Safe("closed", ClosedDuringCountdown), Safe("restart", Restart),
            Safe("two launchers", TwoLaunchers), Safe("no hurry", NoHurry),
            Safe("relay gone", RelayGone), Safe("code in use", CodeInUse), Safe("recordings", Recordings), Safe("bad input", BadInput),
            Safe("real relay", RealRelay)).GetAwaiter().GetResult();
    }

    // ---------------- scenarios ----------------

    private static async Task Meeting(Action<bool, string> check)
    {
        using var relay = new FakeRelay();
        var code = RoomCode.New();
        using var guest = new Player(relay.Address, "Mika");
        check(guest.Lobby.State == LobbyState.Off && !guest.Lobby.StartTogether(), "closed at first");
        guest.Lobby.StopCountdown();
        guest.Lobby.Close();
        guest.Open(RoomCode.Format(code).ToLowerInvariant(), host: false);  // as somebody pastes it
        check(guest.Lobby.State == LobbyState.Connecting, "connecting first");
        check(await Until(() => guest.Lobby.State == LobbyState.Waiting, 1000) && guest.Lobby.Friend == null, "a guest that comes first waits");

        using var host = new Player(relay.Address, "Rowan");
        host.Open(code, host: true);
        check(await Until(() => Both(host, guest, l => l.State == LobbyState.Together), 3500), "the waiting guest gets in by itself");
        check(host.Lobby.Friend == guest.Lobby.Mine && guest.Lobby.Friend == host.Lobby.Mine, "each sees what the other says of itself");

        // Changes arrive at once, and an unchanged value is not sent again.
        guest.Lobby.Mine = guest.Lobby.Mine with { Voice = false, Ready = false, PingMs = 31, Game = GameRun.Running };
        check(await Until(() => host.Lobby.Friend is { Voice: false, Ready: false, PingMs: 31, Game: GameRun.Running }, 500), "a change shows at once");
        check(!host.Lobby.StartTogether() && host.Lobby.CountdownSeconds == null, "no start while the friend is not ready");
        guest.Lobby.Mine = guest.Lobby.Mine with { Ready = true };
        await Until(() => host.Lobby.Friend is { Ready: true }, 500);
        check(!guest.Lobby.StartTogether(), "a guest cannot start");
        host.Lobby.Mine = host.Lobby.Mine with { Ready = false };
        check(!host.Lobby.StartTogether(), "no start while the host is not ready");

        // Toughness: every click arrives once.
        host.Lobby.SendToughness("2");
        host.Lobby.SendToughness("9");
        guest.Lobby.SendToughness("1");
        check(await Until(() => guest.Toughness.Count == 1, 500), "toughness arrives");
        host.Lobby.SendToughness("2");
        check(await Until(() => guest.Toughness.Count == 2, 500), "the same toughness a second time arrives too");

        // Quiet: a Join and a state per side every 2 s, and what the relay answers; nothing comes twice.
        await Task.Delay(300);
        int before = relay.Received, changes = host.Changes + guest.Changes;
        await Task.Delay(4000);
        check(relay.Received - before <= 12, $"quiet when nothing happens ({relay.Received - before} datagrams in 4 s)");
        check(host.Changes + guest.Changes == changes, "no Changed when nothing changed");
        check(guest.Toughness.SequenceEqual(["2", "2"]) && host.Toughness.IsEmpty, "toughness only from the host, only known values, once per click");

        // Leaving shows at once; coming back too, and the old click is not repeated.
        guest.Lobby.Close();
        check(guest.Lobby.State == LobbyState.Off && guest.Lobby.Friend == null, "closed");
        check(await Until(() => host.Lobby.State == LobbyState.Waiting && host.Lobby.Friend == null, 500), "leaving shows at once");
        guest.Open(code, host: false);
        check(await Until(() => Both(host, guest, l => l.State == LobbyState.Together), 1000), "back at once after leaving");
        await Task.Delay(300);
        check(guest.Toughness.Count == 2, "an old toughness is not offered again");
        check(host.Starts + guest.Starts == 0, "nobody started");
    }

    private static async Task Countdown(Action<bool, string> check)
    {
        using var relay = new FakeRelay();
        using var pair = await Pair.Meet(relay.Address);
        var clock = Stopwatch.StartNew();
        check(pair.Host.Lobby.StartTogether() && pair.Host.Lobby.CountdownSeconds == 5, "begins at 5");
        check(!pair.Host.Lobby.StartTogether(), "not twice");
        check(await Until(() => pair.Host.Starts == 1 && pair.Guest.Starts == 1, 7000), "both start");
        check(clock.ElapsedMilliseconds is > 4900 and < 5800, $"at zero ({clock.ElapsedMilliseconds} ms)");
        check(Math.Abs(pair.Host.StartedAt - pair.Guest.StartedAt) < 300, "together");
        await Until(() => Both(pair.Host, pair.Guest, l => l.CountdownSeconds == null), 500);
        await Task.Delay(100);
        foreach (var p in new[] { pair.Host, pair.Guest })
            check(p.Seconds.Distinct().SequenceEqual([5, 4, 3, 2, 1, 0]) || p.Seconds.Distinct().SequenceEqual([5, 4, 3, 2, 1]), $"counts down on both screens ({string.Join(' ', p.Seconds)})");

        // The game runs, ends, and they go again.
        check(pair.Host.Lobby.State == LobbyState.Together, "still together while the games run");
        check(pair.Host.Lobby.StartTogether() && await Until(() => pair.Host.Starts == 2 && pair.Guest.Starts == 2, 7000), "a second time");
        await Task.Delay(500);
        check(pair.Host.Starts == 2 && pair.Guest.Starts == 2, "once per countdown");
    }

    private static async Task Stopping(Action<bool, string> check)
    {
        using var relay = new FakeRelay();
        using var pair = await Pair.Meet(relay.Address);
        foreach (var (who, stop) in new (string, Action)[]
        {
            ("host", pair.Host.Lobby.StopCountdown),
            ("guest", pair.Guest.Lobby.StopCountdown),
            ("guest no longer ready", () => pair.Guest.Lobby.Mine = pair.Guest.Lobby.Mine with { Ready = false }),
        })
        {
            check(pair.Host.Lobby.StartTogether() && await Until(() => pair.Guest.Lobby.CountdownSeconds != null, 500), $"{who}: counting on both sides");
            await Task.Delay(500);
            stop();
            check(await Until(() => Both(pair.Host, pair.Guest, l => l.CountdownSeconds == null), 500), $"{who}: stopped on both sides");
        }
        // The guest took Ready back in the very moment the host pressed Start.
        pair.Guest.Lobby.Mine = pair.Guest.Lobby.Mine with { Ready = true };
        await Until(() => pair.Host.Lobby.Friend!.Ready, 500);
        pair.Guest.Lobby.Mine = pair.Guest.Lobby.Mine with { Ready = false };
        pair.Host.Lobby.StartTogether();
        check(await Until(() => Both(pair.Host, pair.Guest, l => l.CountdownSeconds == null), 1000), "a guest that is not ready refuses");
        await Task.Delay(8000);
        check(pair.Host.Starts + pair.Guest.Starts == 0, "nobody starts after a stop");
    }

    // 40 pairs on a line that loses a third, doubles and reorders; most of them stop, half of those right around zero.
    private static Task BadLine(Action<bool, string> check) => Task.WhenAll(Enumerable.Range(0, 40).Select(async i =>
    {
        var random = new Random(i);
        using var relay = new FakeRelay(i) { Loss = 0.18, Twice = 0.2, DelayMs = 150 };
        using var pair = await Pair.Meet(relay.Address, 25000);
        if (!await Until(pair.Host.Lobby.StartTogether, 10000)) { check(false, $"{i}: no countdown"); return; }
        bool stopped = false;
        int at = random.Next(2) == 0 ? random.Next(5000) : random.Next(4800, 5600);
        if (i % 4 != 0)
        {
            await Task.Delay(at);
            var stopper = i % 2 == 0 ? pair.Host : pair.Guest;
            bool counting = stopper.Lobby.CountdownSeconds > 0;
            stopper.Lobby.StopCountdown();
            stopped = counting && stopper.Lobby.CountdownSeconds == null && stopper.Starts == 0;
        }
        await Task.Delay(9000 - (i % 4 != 0 ? at : 0));
        var result = $"{i}: host {pair.Host.Starts}, guest {pair.Guest.Starts}, stop at {(i % 4 != 0 ? at : -1)}";
        check(pair.Host.Starts == pair.Guest.Starts && pair.Host.Starts <= 1, "both or neither, once - " + result);
        check(!stopped || pair.Host.Starts == 0, "a stop before zero holds - " + result);
        check(i % 4 != 0 || pair.Host.Starts == 1, "without a stop both start - " + result);
    }));

    // The line dies for good at some moment around zero: the guest never starts alone, and before zero nobody does, not
    // even when only what the host says is lost (1) and the guest's promise would still arrive.
    private static Task LineCut(Action<bool, string> check) => Task.WhenAll(Enumerable.Range(0, 12).Select(async i =>
    {
        using var relay = new FakeRelay(i) { DelayMs = 60 };
        using var pair = await Pair.Meet(relay.Address);
        pair.Host.Lobby.StartTogether();
        int at = i < 2 ? 2000 : 4900 + i * 25;
        await Task.Delay(at);
        relay.Lost = (_, fromHost) => fromHost || i != 1;
        await Task.Delay(9000);  // the friend counts as gone after 8 s
        var result = $"cut at {at}: host {pair.Host.Starts}, guest {pair.Guest.Starts}";
        check(pair.Guest.Starts <= pair.Host.Starts, "never the guest alone - " + result);
        check(i > 1 || pair.Host.Starts == 0, "nobody without an agreement - " + result);
        check(Both(pair.Host, pair.Guest, l => l.CountdownSeconds == null), "nobody hangs at zero - " + result);
    }));

    private static async Task LateStart(Action<bool, string> check)
    {
        await Task.WhenAll(One(1500, true), One(4000, false));
        async Task One(int deafMs, bool starts)
        {
            using var relay = new FakeRelay();
            using var pair = await Pair.Meet(relay.Address);
            relay.Lost = (_, fromHost) => fromHost;
            pair.Host.Lobby.StartTogether();
            await Task.Delay(deafMs);
            relay.Lost = null;
            await Task.Delay(9500 - deafMs);
            int want = starts ? 1 : 0;
            check(pair.Host.Starts == want && pair.Guest.Starts == want,
                  $"start message {deafMs} ms late: {(starts ? "both start" : "nobody starts")} (host {pair.Host.Starts}, guest {pair.Guest.Starts})");
        }
    }

    private static async Task ClosedDuringCountdown(Action<bool, string> check)
    {
        await Task.WhenAll(One(true, true), One(true, false), One(false, true), One(false, false));
        async Task One(bool host, bool goodbye)
        {
            using var relay = new FakeRelay();
            using var pair = await Pair.Meet(relay.Address);
            pair.Host.Lobby.StartTogether();
            await Task.Delay(3000);
            var (leaver, other) = host ? (pair.Host, pair.Guest) : (pair.Guest, pair.Host);
            if (!goodbye) relay.Lost = (_, fromHost) => fromHost == host;  // as if its PC lost power
            leaver.Lobby.Close();
            var what = $"{(host ? "host" : "guest")} {(goodbye ? "closes" : "crashes")}";
            if (goodbye) check(await Until(() => other.Lobby is { CountdownSeconds: null, Friend: null }, 500), $"{what}: the other stops at once");
            else check(await Until(() => other.Lobby is { CountdownSeconds: null, Friend: null }, 11000), $"{what}: the other notices");
            await Task.Delay(goodbye ? 6000 : 500);
            check(leaver.Starts + other.Starts == 0, $"{what}: nobody starts");
        }
    }

    // A crashed launcher that comes back: its old place is still taken for 3 s, and nobody calls that "code in use".
    private static async Task Restart(Action<bool, string> check)
    {
        using var relay = new FakeRelay();
        using var pair = await Pair.Meet(relay.Address);
        relay.Lost = (_, fromHost) => !fromHost;
        pair.Guest.Lobby.Close();
        relay.Lost = null;
        using var again = new Player(relay.Address, "Mika2");
        bool alarm = false;
        again.Lobby.Changed += () => alarm |= again.Lobby.State == LobbyState.CodeInUse;
        again.Open(pair.Code, host: false);
        check(await Until(() => pair.Host.Lobby.Friend?.Name == "Mika2" && again.Lobby.Friend != null, 5500), "the restarted launcher is in again");
        check(!alarm, "no false alarm");
        check(pair.Host.Lobby.StartTogether() && await Until(() => pair.Host.Starts == 1 && again.Starts == 1, 7000), "and can start");
        check(pair.Guest.Starts == 0, "the closed one does not");
    }

    // The friend opened the launcher twice, or has two PCs: the second one takes the place while the first is cut off.
    private static async Task TwoLaunchers(Action<bool, string> check)
    {
        using var relay = new FakeRelay();
        using var pair = await Pair.Meet(relay.Address);
        using var second = new Player(relay.Address, "Second");
        second.Open(pair.Code, host: false);
        relay.CutOff = relay.Who(pair.Code, host: false);
        check(await Until(() => pair.Host.Lobby.Friend?.Name == "Second", 7000), "the second gets the place of a silent one");
        relay.CutOff = null;
        second.Lobby.Close();
        check(await Until(() => pair.Host.Lobby.Friend?.Name == "Mika" && pair.Guest.Lobby.State == LobbyState.Together, 13000), "and the first gets it back");
        pair.Host.Lobby.SendToughness("2");
        check(await Until(() => pair.Guest.Toughness.Count == 1, 500), "toughness arrives there too");
    }

    // A changed launcher of the host sends its own countdown: there is still time to stop it.
    private static async Task NoHurry(Action<bool, string> check)
    {
        using var relay = new FakeRelay();
        using var pair = await Pair.Meet(relay.Address);
        var m = Open(pair.Code, 1, relay.Sealed.Last(o => o.FromHost).Frame);
        relay.Lost = (_, fromHost) => fromHost;
        foreach (var (phase, left) in new[] { (1, 5000), (1, 0), (3, 0) })  // counting, at zero, started
        {
            (m["Number"], m["Count"], m["Phase"], m["LeftMs"]) = (m["Number"]!.GetValue<ulong>() + 100, 7, phase, left);
            relay.Inject(pair.Code, toHost: false, [.. new byte[13], .. Seal(pair.Code, 1, m.ToJsonString())]);
            await Task.Delay(200);
        }
        check(pair.Guest.Lobby.CountdownSeconds > 0 && pair.Guest.Starts == 0, "no start without time to stop");
        pair.Guest.Lobby.StopCountdown();
        check(pair.Guest.Lobby.CountdownSeconds == null, "stopped");
    }

    private static async Task RelayGone(Action<bool, string> check)
    {
        // No relay at all, and an address that is none: said so, no exception, no hurry.
        using var none = new Player("127.0.0.1:" + FreePort(), "Rowan");
        using var nonsense = new Player("not an address", "Rowan");
        none.Open(RoomCode.New(), host: true);
        nonsense.Open(RoomCode.New(), host: true);

        using var relay = new FakeRelay();
        using var pair = await Pair.Meet(relay.Address);
        // Restarted, it knows nobody any more: they are together again before they notice.
        relay.Forget();
        await Task.Delay(5000);
        pair.Guest.Lobby.Mine = pair.Guest.Lobby.Mine with { PingMs = 77 };
        check(await Until(() => pair.Host.Lobby.Friend?.PingMs == 77, 1000), "a restarted relay does not part them");
        check(await Until(() => Both(none, nonsense, l => l.State == LobbyState.NoAnswer), 4000), "no relay: no answer");
        // Gone for longer.
        relay.Lost = (_, _) => true;
        check(await Until(() => Both(pair.Host, pair.Guest, l => l is { State: LobbyState.NoAnswer, Friend: null }), 11000), "a lost line shows as no answer");
        relay.Lost = null;
        check(await Until(() => Both(pair.Host, pair.Guest, l => l.State == LobbyState.Together), 13000), "together again by itself");
    }

    private static async Task CodeInUse(Action<bool, string> check)
    {
        using var relay = new FakeRelay();
        using var pair = await Pair.Meet(relay.Address);
        using var host2 = new Player(relay.Address, "Other");
        using var guest2 = new Player(relay.Address, "Third");
        host2.Open(pair.Code, host: true);
        guest2.Open(pair.Code, host: false);
        check(await Until(() => Both(host2, guest2, l => l.State == LobbyState.CodeInUse), 8500), "a second host or guest is told");
        check(pair.Host.Lobby.Friend?.Name == "Mika" && pair.Guest.Lobby.Friend?.Name == "Rowan", "the two in the lobby are not disturbed");
        pair.Dispose();
        check(await Until(() => Both(host2, guest2, l => l.State == LobbyState.Together), 5000), "and gets in when they leave");
    }

    private static async Task Recordings(Action<bool, string> check)
    {
        using var relay = new FakeRelay();
        var code = RoomCode.New();
        List<(byte[] Frame, bool FromHost)> old;
        using (var evening = await Pair.Meet(relay.Address, code: code))
        {
            evening.Host.Lobby.StartTogether();
            await Until(() => evening.Host.Starts + evening.Guest.Starts == 2, 7000);
            await Task.Delay(300);
            old = relay.Sealed.ToList();
        }
        check(old.Count(o => o.FromHost) > 20 && old.Count(o => !o.FromHost) > 20, "something recorded");

        // The next evening, same code. Whoever sits on the line lets nothing through but his recordings.
        using var host = new Player(relay.Address, "Rowan");
        using var guest = new Player(relay.Address, "Mika");
        relay.Lost = (frame, _) => frame[4] == 2;
        host.Open(code, host: true);
        await Until(() => host.Lobby.State == LobbyState.Waiting, 1000);
        guest.Open(code, host: false);
        await Until(() => guest.Lobby.State == LobbyState.Waiting, 1000);
        void Play(IEnumerable<(byte[] Frame, bool FromHost)> frames, bool toHost) { foreach (var o in frames) relay.Inject(code, toHost, o.Frame); }
        Play(old.Where(o => !o.FromHost), toHost: true);
        Play(old.Where(o => o.FromHost), toHost: false);
        Play(relay.Sealed.ToList().Where(o => o.FromHost), toHost: true);  // its own words sent back
        await Task.Delay(500);
        bool Nothing() => Both(host, guest, l => l is { State: LobbyState.Waiting, Friend: null, CountdownSeconds: null }) && host.Starts + guest.Starts == 0;
        check(Nothing(), "recordings of another evening do nothing");
        relay.Lost = (frame, _) => { if (frame[4] == 2) frame[RandomNumberGenerator.GetInt32(13, frame.Length)] ^= 0x10; return false; };
        await Task.Delay(2500);
        check(Nothing(), "damaged messages do nothing");
        relay.Lost = null;
        check(await Until(() => Both(host, guest, l => l.State == LobbyState.Together), 3000), "the real ones do");

        // The same visit: old messages of the friend, after newer ones.
        guest.Lobby.Mine = guest.Lobby.Mine with { PingMs = 1 };
        await Until(() => host.Lobby.Friend?.PingMs == 1, 500);
        guest.Lobby.Mine = guest.Lobby.Mine with { PingMs = 2 };
        await Until(() => host.Lobby.Friend?.PingMs == 2, 500);
        host.Changes = 0;
        Play(relay.Sealed.ToList().Where(o => !o.FromHost).Reverse(), toHost: true);
        await Task.Delay(300);
        check(host.Lobby.Friend?.PingMs == 2 && host.Changes == 0, "overtaken and repeated messages change nothing");

        // The guest leaves and is back before its goodbye arrives.
        var late = new ConcurrentQueue<(byte[], bool)>();
        relay.Lost = (frame, fromHost) => { if (fromHost || frame[4] != 2) return false; late.Enqueue((frame, false)); return true; };
        guest.Lobby.Close();
        await Until(() => late.Count == 2, 500);
        relay.Lost = null;
        guest.Open(code, host: false);
        await Until(() => guest.Lobby.State == LobbyState.Together, 3000);
        await Task.Delay(300);
        host.Changes = 0;
        Play(late, toHost: true);
        await Task.Delay(300);
        check(late.Count == 2 && host.Lobby.State == LobbyState.Together && host.Changes == 0, "a late goodbye does not hide the friend");
    }

    // A guest written from the description alone: the room id, the key and the sealing are what Lobby.cs says, and a
    // friend's launcher that sends nonsense (it has the code, so it can seal) harms nobody.
    private static async Task BadInput(Action<bool, string> check)
    {
        using var relay = new FakeRelay();
        var code = RoomCode.New();
        using var host = new Player(relay.Address, "Rowan");
        host.Open(code, host: true);
        await Until(() => host.Lobby.State == LobbyState.Waiting, 1000);

        var id = SHA256.HashData(Encoding.ASCII.GetBytes("cdmp-lobby-v1" + code))[..8];
        check(!id.SequenceEqual(SHA256.HashData(Encoding.ASCII.GetBytes("cdmp-room-v1" + code))[..8]), "not the mod's own room");
        using var udp = new UdpClient();
        udp.Connect(IPAddress.Loopback, relay.Port);
        udp.Send(RelayPing.Request(id));
        void Say(string json) => udp.Send([(byte)'C', (byte)'D', (byte)'R', 1, 2, .. id, .. Seal(code, 2, json)]);
        using var limit = new CancellationTokenSource(5000);
        ulong visit = 0;
        while (visit == 0)
        {
            var d = (await udp.ReceiveAsync(limit.Token)).Buffer;
            if (d[4] != 0x83) { await Task.Delay(50); Say("""{"From":5,"To":0,"Number":1}"""); continue; }  // hello
            visit = Open(code, 1, d)["From"]!.GetValue<ulong>();
        }
        check(host.Lobby.Friend == null, "a hello alone is not a friend");

        int number = 10;
        string Info(string fields) => $$"""{"From":5,"To":{{visit}},"Number":{{++number}},"Info":{ {{fields}} } }""";
        foreach (var bad in new[]
        {
            "", "null", "[]", "5", "{", "\0\0\0", new string('[', 300), $$"""{"From":5,"To":{{visit}},"Number":-1}""",
            $$"""{"From":5,"To":{{visit}},"Number":99999999999999999999999}""", $$"""{"From":5,"To":{{visit}},"Number":9,"Info":[]}""",
            $$"""{"From":5,"To":{{visit}},"Number":9,"Info":{"Name":7} }""", $$"""{"From":5,"To":{{visit}},"Number":9,"Phase":"x"}""",
        }) Say(bad);
        udp.Send(new byte[1]);
        udp.Send([(byte)'C', (byte)'D', (byte)'R', 1, 2, .. id]);
        await Task.Delay(200);
        check(host.Lobby.State == LobbyState.Waiting && host.Lobby.Friend == null, "nonsense is dropped");

        Say(Info(""));
        check(await Until(() => host.Lobby.Friend != null, 500) && host.Lobby.Friend is { Name: "Player", ModVersion: "", ModId: "", Ready: false, EnemyHpScale: "1.5" },
              "missing values are empty, not null");
        Say(Info($"\"Name\":\"C\\u0007\\nx{new string('n', 400)}\",\"ModVersion\":\"1.2.3 <b>\",\"ModId\":\"{new string('A', 300)}\",\"LauncherVersion\":\"0.7.0\"," +
                 "\"PingMs\":-5,\"EnemyHpScale\":\"99\",\"Game\":77,\"Ready\":true"));
        check(await Until(() => host.Lobby.Friend is { Ready: true }, 500), "strange values do not hide the friend");
        check(host.Lobby.Friend is { LauncherVersion: "0.7.0", ModVersion: "", ModId: "", PingMs: null, EnemyHpScale: "1.5", Game: GameRun.Closed }
              && host.Lobby.Friend.Name == "Cx" + new string('n', 22), "every value is cut to what it may be");

        // Every phase there is and some there are not, for a countdown that is not running.
        for (int phase = -1; phase < 7; phase++) Say(Info($"\"Ready\":true").Replace("\"Info\"", $"\"Count\":0,\"Phase\":{phase},\"LeftMs\":-2147483648,\"ToughnessNumber\":{phase},\"Toughness\":\"2\",\"Info\""));
        await Task.Delay(200);
        check(host.Starts == 0 && host.Lobby.CountdownSeconds == null && host.Toughness.IsEmpty, "a guest cannot start the host's game");
        check(host.Lobby.State == LobbyState.Together, "and the lobby lives on");
    }

    private static async Task RealRelay(Action<bool, string> check)
    {
        // <work>\<copy>\launcher.tests\bin\Release\net10.0-windows\win-x64 -> <work>\main\build\bin\RelWithDebInfo
        var exe = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, @"..\..\..\..\..\build\bin\RelWithDebInfo\CrimsonTogetherRelay.exe"));
        if (!File.Exists(exe))
        {
            Console.WriteLine($"skipped: the lobby against the real relay (no {exe})");
            return;
        }
        int port = FreePort();
        Process Begin() => Process.Start(new ProcessStartInfo(exe, $"--port {port} --loopback --quiet") { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true })!;
        var relay = Begin();
        try
        {
            using var pair = await Pair.Meet("localhost:" + port, 6000);
            check(pair.Host.Lobby.State == LobbyState.Together, "they meet");
            using var other = new Player("127.0.0.1:" + port, "Other");
            other.Open(pair.Code, host: true);
            check(pair.Host.Lobby.StartTogether() && await Until(() => pair.Host.Starts == 1 && pair.Guest.Starts == 1, 7000), "they start together");
            check(await Until(() => other.Lobby.State == LobbyState.CodeInUse, 3000), "a second host is told");
            other.Lobby.Close();
            relay.Kill();
            relay.WaitForExit();
            relay.Dispose();
            relay = Begin();
            pair.Guest.Lobby.Mine = pair.Guest.Lobby.Mine with { PingMs = 55 };
            check(await Until(() => pair.Host.Lobby.Friend?.PingMs == 55 && pair.Guest.Lobby.State == LobbyState.Together, 9000), "together after a restart of the relay program");
            pair.Guest.Lobby.Close();
            check(await Until(() => pair.Host.Lobby.State == LobbyState.Waiting, 500), "leaving shows at once");
            pair.Guest.Open(pair.Code, host: false);
            check(await Until(() => Both(pair.Host, pair.Guest, l => l.State == LobbyState.Together), 1000), "and coming back");
        }
        finally
        {
            relay.Kill();
            relay.Dispose();
        }
    }

    // ---------------- helpers ----------------

    private static async Task<bool> Until(Func<bool> ok, int ms)
    {
        for (long end = Environment.TickCount64 + ms; !ok(); await Task.Delay(15))
            if (Environment.TickCount64 > end) return false;
        return true;
    }

    private static bool Both(Player a, Player b, Func<Lobby, bool> ok) => ok(a.Lobby) && ok(b.Lobby);

    private static AesGcm Key(string code) => new(SHA256.HashData(Encoding.ASCII.GetBytes("cdmp-lobby-key-v1" + code)), 16);

    /// <summary>What a launcher in this role (1 = host, 2 = guest) would send, without the frame around it.</summary>
    private static byte[] Seal(string code, byte role, string json)
    {
        using var aes = Key(code);
        var plain = Encoding.UTF8.GetBytes(json);
        var box = new byte[12 + plain.Length + 16];
        RandomNumberGenerator.Fill(box.AsSpan(0, 12));
        aes.Encrypt(box.AsSpan(0, 12), plain, box.AsSpan(12, plain.Length), box.AsSpan(12 + plain.Length), [role]);
        return box;
    }

    private static JsonNode Open(string code, byte role, byte[] frame)
    {
        using var aes = Key(code);
        var plain = new byte[frame.Length - 13 - 28];
        aes.Decrypt(frame.AsSpan(13, 12), frame.AsSpan(25, plain.Length), frame.AsSpan(^16), plain, [role]);
        return JsonNode.Parse(plain)!;
    }

    internal static int FreePort()
    {
        using var udp = new UdpClient(new IPEndPoint(IPAddress.Loopback, 0));
        return ((IPEndPoint)udp.Client.LocalEndPoint!).Port;
    }

    private sealed class Player : IDisposable
    {
        public readonly Lobby Lobby;
        private readonly string _relay;
        public volatile int Starts, Changes;
        public long StartedAt;
        public readonly ConcurrentQueue<string> Toughness = new();
        public readonly ConcurrentQueue<int> Seconds = new();

        public Player(string relay, string name)
        {
            _relay = relay;
            Lobby = new Lobby(new LobbyInfo(name, "0.7.0", "0.6.0", "0123456789ABCDEF", 0x6B07E5E9, 24, true, "1.5", true, true, GameRun.Closed));
            // The events come one after the other, so plain counters do.
            Lobby.Changed += () => { Changes++; if (Lobby.CountdownSeconds is { } s) Seconds.Enqueue(s); };
            Lobby.StartGame += () => { StartedAt = Environment.TickCount64; Starts++; };
            Lobby.ToughnessReceived += Toughness.Enqueue;
        }

        public void Open(string code, bool host) => Lobby.Open(_relay, code, host);
        public void Dispose() => Lobby.Dispose();
    }

    private sealed class Pair(string code, Player host, Player guest) : IDisposable
    {
        public readonly string Code = code;
        public readonly Player Host = host, Guest = guest;

        public static async Task<Pair> Meet(string relay, int ms = 5000, string? code = null)
        {
            var pair = new Pair(code ?? RoomCode.New(), new Player(relay, "Rowan"), new Player(relay, "Mika"));
            pair.Host.Open(pair.Code, host: true);
            pair.Guest.Open(pair.Code, host: false);
            if (!await Until(() => Both(pair.Host, pair.Guest, l => l.State == LobbyState.Together), ms)) throw new TimeoutException("the two never met");
            return pair;
        }

        public void Dispose() { Host.Dispose(); Guest.Dispose(); }
    }

    /// <summary>What a lobby meets of src/common/relay.cpp (frame version 1), on a line that loses, doubles, delays and reorders in both directions.</summary>
    internal sealed class FakeRelay : IDisposable
    {
        private sealed class Place { public IPEndPoint? Who; public long Heard; }

        private readonly UdpClient _udp = new(new IPEndPoint(IPAddress.Loopback, 0));
        private readonly Dictionary<ulong, Place[]> _rooms = [];
        private readonly Random _random;
        private int _received;

        public double Loss, Twice;
        public int DelayMs;
        /// <summary>(datagram, from the host?) -> lost on its way to the relay. May also damage it.</summary>
        public volatile Func<byte[], bool, bool>? Lost;
        /// <summary>One launcher nothing arrives from any more.</summary>
        public volatile IPEndPoint? CutOff;
        public readonly ConcurrentQueue<(byte[] Frame, bool FromHost)> Sealed = new();
        public int Received => _received;
        public int Port => ((IPEndPoint)_udp.Client.LocalEndPoint!).Port;
        public string Address => "127.0.0.1:" + Port;

        public FakeRelay(int seed = 1)
        {
            _random = new Random(seed);
            _udp.Client.IOControl(-1744830452, [0], null);  // SIO_UDP_CONNRESET off, as in src/common/udp.cpp: a launcher that left must not stop the relay
            Task.Run(async () =>
            {
                try
                {
                    while (true)
                    {
                        var r = await _udp.ReceiveAsync();
                        Interlocked.Increment(ref _received);
                        Line(() => Take(r.Buffer, r.RemoteEndPoint));
                    }
                }
                catch (Exception e) when (e is SocketException or ObjectDisposedException) { }
            });
        }

        public void Forget() { lock (_rooms) _rooms.Clear(); }

        private static ulong Id(string code) => BitConverter.ToUInt64(SHA256.HashData(Encoding.ASCII.GetBytes("cdmp-lobby-v1" + code)));

        public IPEndPoint? Who(string code, bool host) { lock (_rooms) return _rooms[Id(code)][host ? 0 : 1].Who; }

        /// <summary>A sealed frame, as recorded, to one of the two in the room.</summary>
        public void Inject(string code, bool toHost, byte[] frame) => Reply(Who(code, toHost)!, 0x83, Id(code), frame.AsSpan(13));

        private void Line(Action deliver)
        {
            var delays = new List<int>();
            lock (_random)
            {
                if (_random.NextDouble() < Loss) return;
                delays.Add(_random.Next(DelayMs));
                if (_random.NextDouble() < Twice) delays.Add(_random.Next(DelayMs));
            }
            foreach (int ms in delays)
            {
                if (ms == 0) deliver();
                else Task.Delay(ms).ContinueWith(_ => deliver());
            }
        }

        private void Take(byte[] d, IPEndPoint from)
        {
            lock (_rooms)
            {
                if (from.Equals(CutOff) || d.Length < 13 || d[0] != 'C' || d[1] != 'D' || d[2] != 'R' || d[3] != 1) return;
                long now = Environment.TickCount64;
                ulong id = BitConverter.ToUInt64(d, 5);
                _rooms.TryGetValue(id, out var room);
                foreach (var p in room ?? []) if (now - p.Heard >= 15000) p.Who = null;
                int me = d[4] == 1 && d.Length >= 64 ? d[13] - 1 : Array.FindIndex(room ?? [], p => from.Equals(p.Who));
                if (me is < 0 or > 1 || Lost?.Invoke(d, me == 0) == true) return;
                switch (d[4])
                {
                    case 1 when d.Length >= 64:
                        if (me == 1 && room?[0].Who == null) { Reply(from, 0x81, id, [2, 0]); return; }  // nobody hosts
                        room ??= _rooms[id] = [new Place(), new Place()];
                        // Everybody here has the same address, so a quiet place is free after 3 s.
                        if (room[me].Who is { } holder && !holder.Equals(from) && now - room[me].Heard < 3000) { Reply(from, 0x81, id, [(byte)(me == 0 ? 1 : 3), 1]); return; }
                        (room[me].Who, room[me].Heard) = (from, now);
                        Reply(from, 0x81, id, [0, (byte)(room[1 - me].Who != null ? 1 : 0)]);
                        break;
                    case 2:
                        room![me].Heard = now;
                        Sealed.Enqueue((d, me == 0));
                        if (room[1 - me].Who is { } friend) Reply(friend, 0x83, id, d.AsSpan(13));
                        break;
                    case 3:
                        room![me].Who = null;
                        if (room[1 - me].Who is { } left) Reply(left, 0x82, id, [0]);
                        break;
                }
            }
        }

        private void Reply(IPEndPoint to, byte type, ulong room, ReadOnlySpan<byte> body)
        {
            byte[] frame = [(byte)'C', (byte)'D', (byte)'R', 1, type, .. BitConverter.GetBytes(room), .. body];
            Line(() =>
            {
                try { _udp.Send(frame, to); }
                catch (Exception e) when (e is SocketException or ObjectDisposedException) { }
            });
        }

        public void Dispose() => _udp.Dispose();
    }
}
