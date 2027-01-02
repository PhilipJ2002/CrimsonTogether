// The way between the two players: which network of this PC counts, the address in an invite, and the relay on the host's own PC.
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using Cdmp.Launcher;

internal static class LineTests
{
    public static void Run(Action<bool, string> check)
    {
        Networks(check);
        Addresses(check);
        Firewall(check);
        ModelTests.OnWindowThread(() => RelayAsync(check));
    }

    private static void Networks(Action<bool, string> check)
    {
        static LineKind? Kind(string card, string address, bool gateway = false, int prefix = 24) => Line.Of(card, gateway, IPAddress.Parse(address), prefix)?.Kind;
        check(Kind("Radmin VPN Famatech Radmin VPN Ethernet Adapter", "26.5.17.203", prefix: 8) == LineKind.Radmin, "line: Radmin VPN");
        check(Kind("Radmin VPN Famatech Radmin VPN Ethernet Adapter", "169.254.10.1") == null, "line: Radmin VPN without its address yet");
        check(Line.Of("Radmin VPN Famatech Radmin VPN Ethernet Adapter", false, IPAddress.Parse("26.5.17.203"), 8, radminOff: true) == null, "line: Radmin VPN switched off");
        check(Kind("Ethernet Realtek PCIe", "26.5.17.203", gateway: true) == null, "line: 26.x on another card is the internet");
        check(Kind("Tailscale Tailscale Tunnel", "100.101.102.103", prefix: 32) == LineKind.Tailscale && Kind("Ethernet Realtek PCIe", "100.101.102.103", gateway: true) == null, "line: Tailscale, but not a provider's shared address");
        check(Kind("Hamachi LogMeIn Hamachi Virtual Ethernet Adapter", "25.1.2.3", prefix: 8) == LineKind.Hamachi, "line: Hamachi");
        check(Kind("ZeroTier One [abc] ZeroTier Virtual Port", "10.147.17.5") == LineKind.ZeroTier, "line: ZeroTier");
        check(Kind("Wi-Fi Intel(R) Wi-Fi 6", "192.168.1.20", gateway: true) == LineKind.Home, "line: the home network");
        check(Kind("vEthernet (Default Switch) Hyper-V Virtual Ethernet Adapter", "172.18.16.1", prefix: 20) == null && Kind("Loopback", "127.0.0.1", prefix: 8) == null
              && Kind("Ethernet Realtek PCIe", "84.23.11.5", gateway: true) == null, "line: a virtual machine's network, this PC and the internet are none");

        Line radmin = new(LineKind.Radmin, IPAddress.Parse("26.5.17.203"), 8), home = new(LineKind.Home, IPAddress.Parse("192.168.1.20"), 24), tail = new(LineKind.Tailscale, IPAddress.Parse("100.101.102.103"), 32);
        check(radmin.Reaches("26.200.1.2") && tail.Reaches("100.70.1.2") && home.Reaches("192.168.1.99"), "line: a friend in the same network");
        check(!home.Reaches("26.200.1.2") && !home.Reaches("192.168.2.99") && !radmin.Reaches("25.1.2.3") && !radmin.Reaches("192.168.1.99"), "line: a friend in another one");
    }

    private static void Addresses(Action<bool, string> check)
    {
        check(Line.Find("paste this whole message: 4K7Q-M2XP-9TBD-3RNW 26.5.17.203") == "26.5.17.203" && Line.Find("Come: 192.168.1.20.") == "192.168.1.20", "address: found in an invite");
        const string old = "[30.12. 20:14] Rowan: paste this whole message: 4K7Q-M2XP-9TBD-3RNW 26.1.1.1", now = "[31.12. 19:02] Rowan: paste this whole message: 7H3D-M2XP-9TBD-3RNW 26.2.2.2\r\nare you there? 192.168.1.1";
        foreach (var older in new[] { old, old.Replace(" 26.1.1.1", "") })
            check((RoomCode.Find($"{older}\n{now}"), Line.Find($"{older}\n{now}")) == ("7H3DM2XP9TBD3RNW", "26.2.2.2"), "address: the newest invite of a chat, code and address from the same one");
        check((RoomCode.Find(old), Line.Find(old)) == ("4K7QM2XP9TBD3RNW", "26.1.1.1"), "address: one message with a name and a time");
        foreach (var bad in new[] { null, "", "4K7Q-M2XP-9TBD-3RNW", "8.8.8.8", "127.0.0.1", "0.0.0.0", "255.255.255.255", "26.5.17", "26.5.17.256", "26.5.17.203.4", "026.5.17.203", "1.0.26.5.17.203",
                                    "x26.5.17.203", "26.5.17.203x", "26.5.17.203.example.com", "100.128.0.1", "172.32.0.1", "٢٦.5.17.203", new string('1', 100_000) })
            check(Line.Find(bad) == null, $"address: refused: {bad?[..Math.Min(bad.Length, 30)]}");
    }

    private static void Firewall(Action<bool, string> check)
    {
        var before = OwnRelay.FirewallRules;
        bool Blocked(string rule)
        {
            OwnRelay.FirewallRules = () => ["v2.32|Action=Block|Active=TRUE|Dir=In|Protocol=17|App=C:\\other.exe|Name=other|", rule];
            return OwnRelay.IsBlocked();
        }
        string Rule(string action = "Block", string active = "TRUE", string dir = "In") => $"v2.32|Action={action}|Active={active}|Dir={dir}|Protocol=17|Profile=Public|App={OwnRelay.FilePath.ToUpperInvariant()}|Name=Crimson Together|";
        check(Blocked(Rule()), "firewall: a rule that blocks our relay");
        check(!Blocked(Rule("Allow")) && !Blocked(Rule(active: "FALSE")) && !Blocked(Rule(dir: "Out")) && !Blocked("nonsense"), "firewall: rules that do not");
        OwnRelay.FirewallRules = before;
    }

    [DllImport("ntdll")] private static extern int NtSuspendProcess(IntPtr process);
    [DllImport("ntdll")] private static extern int NtResumeProcess(IntPtr process);

    private static async Task RelayAsync(Action<bool, string> check)
    {
        static async Task<bool> Answers() => await RelayPing.MeasureAsync($"127.0.0.1:{OwnRelay.Port}", 1, 500) != null;
        static int Running()
        {
            int n = 0;
            foreach (var p in Process.GetProcessesByName("CrimsonTogetherRelay"))
                using (p)
                    try { if (string.Equals(p.MainModule?.FileName, OwnRelay.FilePath, StringComparison.OrdinalIgnoreCase)) n++; }
                    catch (Exception e) when (e is System.ComponentModel.Win32Exception or InvalidOperationException) { }  // it has just ended, or is not ours
            return n;
        }

        // Something else is on the port: said, not waited for.
        using (new UdpClient(new IPEndPoint(IPAddress.Loopback, OwnRelay.Port)))
            check((await new OwnRelay().OpenAsync()).Contains($"UDP {OwnRelay.Port}"), "own relay: the port is taken");

        // A damaged file is replaced; it runs once, also for a launcher that is opened twice or again.
        File.WriteAllText(OwnRelay.FilePath, "damaged");
        OwnRelay mine = new(), second = new();
        var said = await Task.WhenAll(mine.OpenAsync(), second.OpenAsync());
        check(await Answers() && Running() == 1 && said.Any(s => s == ""), $"own relay: started once ({Running()}: '{said[0]}', '{said[1]}')");
        check(await mine.OpenAsync() == "" && await second.OpenAsync() == "" && Running() == 1, "own relay: and used from then on");
        mine.Stop();
        second.Stop();
        for (int i = 0; i < 100 && Running() > 0; i++) await Task.Delay(20);
        check(Running() == 0 && !await Answers(), "own relay: ends with the launcher");

        // The launcher is closed while they play: the friend's game is connected through this relay.
        bool plays = false;
        var m = new Model(new Settings { Name = "Rowan" }) { FindGame = () => null, GameRuns = () => plays, FindLines = () => [] };
        check((await m.OpenRelayAsync()).Ok && await Answers(), $"own relay: for the lobby ({m.RelayProblem})");
        plays = true;
        m.Close();
        check(await Answers(), "own relay: outlives the launcher while the game runs");
        plays = false;
        m.Close();
        for (int i = 0; i < 100 && Running() > 0; i++) await Task.Delay(20);
        check(!await Answers(), "own relay: and not when it does not");

        // Left alone, as after a crash or the end of the game, it goes by itself; while something on this PC uses it, it stays.
        using var relay = Process.Start(new ProcessStartInfo(OwnRelay.FilePath, $"--port {OwnRelay.Port} --loopback --quiet --idle 2") { UseShellExecute = false, CreateNoWindow = true })!;
        for (var clock = Stopwatch.StartNew(); clock.ElapsedMilliseconds < 4000; await Task.Delay(400)) await Answers();
        check(!relay.HasExited, "own relay: stays while it is used");
        // The PC sleeps for longer than that: nobody could speak meanwhile, so it still waits for them afterwards.
        NtSuspendProcess(relay.Handle);
        await Task.Delay(3000);
        NtResumeProcess(relay.Handle);
        await Task.Delay(500);
        check(!relay.HasExited && await Answers(), "own relay: is still there after a sleep");
        check(relay.WaitForExit(6000) && relay.ExitCode == 0, "own relay: ends when nobody needs it");
        if (!relay.HasExited) relay.Kill();
    }
}
