// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using Microsoft.Win32;

namespace Cdmp.Launcher;

/// <summary>
/// The relay (tools/relay) on the host's own PC: both lobbies and both games meet there, no other server takes part.
/// The launcher carries the program and starts it without a window. It ends itself when neither the lobby nor the game of
/// this PC has used it for a while. So closing the launcher never cuts a running game, and a crash leaves nothing behind.
/// </summary>
internal sealed class OwnRelay
{
    // A start through Steam may take a while until the mod joins, with no launcher open meanwhile.
    private const int IdleSeconds = 180;

    // The tests put a free port and "--loopback" here: then Windows' firewall has nothing to ask.
    // shortcut: always this port, put another one into the invite if a player's PC ever has it in use
    internal static int Port = 37020;
    internal static string More = "";
    internal static Func<IEnumerable<string>> FirewallRules = ReadFirewallRules;

    /// <summary>Always the same place: the firewall remembers its answer by it.</summary>
    internal static string FilePath => Path.Combine(Path.GetDirectoryName(Settings.FilePath)!, "CrimsonTogetherRelay.exe");

    private Process? _mine;

    private static async Task<bool> AnswersAsync() => await RelayPing.MeasureAsync($"127.0.0.1:{Port}", tries: 1, timeoutMs: 500) != null;

    /// <summary>It runs afterwards: "". Else why not. One that runs already is used, also that of a launcher closed during the game.</summary>
    public async Task<string> OpenAsync()
    {
        if (await AnswersAsync()) return "";
        try
        {
            var program = Mod.Payload("payload.CrimsonTogetherRelay.exe");
            if (!Mod.SameBytes(FilePath, program))
            {
                Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
                Mod.Write(FilePath, program);
                if (!Mod.SameBytes(FilePath, program)) return Stopped;
            }
            _mine?.Dispose();
            _mine = Process.Start(new ProcessStartInfo(FilePath, $"--port {Port} --quiet --idle {IdleSeconds} {More}")
                { UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = Path.GetDirectoryName(FilePath) })!;
            for (int i = 0; i < 20; i++)
            {
                if (await AnswersAsync()) return "";  // first: a second launcher may have been faster with the port
                if (_mine.HasExited) return _mine.ExitCode == 2 ? L.F("Another program uses the network port of Crimson Together (UDP {0}). Close it, or restart the PC.", Port) : Stopped;
                await Task.Delay(100);
            }
            return Stopped;
        }
        catch (Exception e) { return L.F("The connection program could not start ({0}).", e.Message); }
    }

    private static string Stopped => L.T("The connection program did not start. A virus scanner may have stopped it.");

    /// <summary>The one this launcher started. After the lobby's goodbye, which it still has to pass on.</summary>
    public void Stop()
    {
        if (_mine == null) return;
        Thread.Sleep(100);
        try { _mine.Kill(); }
        catch (Exception e) when (e is InvalidOperationException or System.ComponentModel.Win32Exception) { }  // it has ended
        _mine.Dispose();
        _mine = null;
    }

    /// <summary>Windows' firewall keeps the friend out: that is what "Cancel" makes of its question.</summary>
    public static bool IsBlocked() => FirewallRules().Any(r => r.Contains("|Action=Block|") && r.Contains("|Active=TRUE|") && r.Contains("|Dir=In|")
        && r.Contains($"|App={FilePath}|", StringComparison.OrdinalIgnoreCase));

    /// <summary>Only read, never changed. Lines like "v2.31|Action=Block|Active=TRUE|Dir=In|Protocol=17|Profile=Public|App=C:\...|Name=...|" (MS-GPFAS).</summary>
    private static IEnumerable<string> ReadFirewallRules()
    {
        try
        {
            using var rules = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Services\SharedAccess\Parameters\FirewallPolicy\FirewallRules");
            return rules?.GetValueNames().Select(n => rules.GetValue(n) as string ?? "").ToList() ?? [];
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Security.SecurityException) { return []; }
    }
}
