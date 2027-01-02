// Checks for the status in Discord (Discord.cs) against a stand-in for Discord's pipe. The pipes have a name of their own:
// the real Discord on this PC is never asked anything.
using System.Buffers.Binary;
using System.Diagnostics;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;
using Cdmp.Launcher;

internal static class DiscordTests
{
    private const string Id = "123456789012345678";
    private const string Ready = """{"cmd":"DISPATCH","evt":"READY","data":{"v":1,"user":{"id":"1","username":"rowan"}},"nonce":null}""";
    private static readonly TimeSpan Soon = TimeSpan.FromSeconds(20);  // a failed test ends too

    /// <summary>One connection of a Discord that is not one.</summary>
    private sealed class FakeDiscord(string pipe) : IDisposable
    {
        public readonly NamedPipeServerStream Pipe = new(pipe, PipeDirection.InOut, 2, PipeTransmissionMode.Byte, PipeOptions.Asynchronous);

        /// <summary>A player's launcher comes and is let in. Gives its handshake.</summary>
        public async Task<string> WelcomeAsync()
        {
            await Pipe.WaitForConnectionAsync().WaitAsync(Soon);
            var hello = await ReadAsync();
            await SendAsync(1, Ready);
            return hello;
        }

        /// <summary>The next frame as "opcode json", or "gone" when the launcher has closed the pipe.</summary>
        public async Task<string> ReadAsync()
        {
            try
            {
                var head = new byte[8];
                await Pipe.ReadExactlyAsync(head).AsTask().WaitAsync(Soon);
                var body = new byte[BinaryPrimitives.ReadInt32LittleEndian(head.AsSpan(4))];
                await Pipe.ReadExactlyAsync(body).AsTask().WaitAsync(Soon);
                return BinaryPrimitives.ReadInt32LittleEndian(head) + " " + Encoding.UTF8.GetString(body);
            }
            catch (EndOfStreamException) { return "gone"; }
        }

        public Task SendAsync(uint op, string json) => SendAsync(op, (uint)Encoding.UTF8.GetByteCount(json), json);

        public async Task SendAsync(uint op, uint length, string json)
        {
            try { await Pipe.WriteAsync((byte[])[.. BitConverter.GetBytes(op), .. BitConverter.GetBytes(length), .. Encoding.UTF8.GetBytes(json)]).AsTask().WaitAsync(Soon); }
            catch (IOException) { }  // the launcher hung up after the header
        }

        public void Dispose() => Pipe.Dispose();
    }

    // .NET's own pipe server cannot say how long a client has to wait for a place.
    [DllImport("kernel32", CharSet = CharSet.Unicode)]
    private static extern SafePipeHandle CreateNamedPipeW(string name, uint access, uint mode, uint places, uint outSize, uint inSize, uint wait, nint security);

    public static async Task RunAsync(Action<bool, string> check)
    {
        L.Use("en");
        string pipes = "CrimsonTogether-test-" + Guid.NewGuid().ToString("N") + "-", first = pipes + 0;
        DiscordStatus Make(string id = Id) => new(id, pipes)
        {
            UpdateEvery = TimeSpan.FromMilliseconds(400), RetryEvery = TimeSpan.FromMilliseconds(100), AnswerWithin = TimeSpan.FromMilliseconds(500),
        };
        string Set(int nonce, string activity) =>
            $$"""1 {"cmd":"SET_ACTIVITY","args":{"pid":{{Environment.ProcessId}}{{activity}}},"nonce":"{{nonce}}"}""";
        const string Alone = ""","activity":{"state":"Playing alone","assets":{"large_image":"logo"}}""";
        const string Lobby = ""","activity":{"state":"In the lobby","assets":{"large_image":"logo"},"party":{"size":[2,2]}}""";
        const string Waiting = ""","activity":{"state":"Waiting in the lobby","assets":{"large_image":"logo"}}""";

        // No application at Discord yet: nothing happens, and the window can tell.
        using (var none = Make(id: ""))
        using (var server = new FakeDiscord(first))
        {
            var visit = server.Pipe.WaitForConnectionAsync();
            none.Show(DiscordState.PlayingAlone);
            await Task.Delay(300);
            check(!none.Available && !visit.IsCompleted, "discord: without an application number nobody is asked");
        }
        using (var real = new DiscordStatus())
            check(real.Available == DiscordStatus.AppId.Length > 0 && DiscordStatus.AppId.All(char.IsAsciiDigit), "discord: the application number is a number or not there yet");

        // Discord starts later than the status. Then: the exact bytes, PING, every state, and nothing twice.
        using (var status = Make())
        {
            var began = DateTimeOffset.FromUnixTimeSeconds(1_800_000_000);
            status.Show(DiscordState.PlayingTogether, began);
            await Task.Delay(300);
            using var server = new FakeDiscord(first);
            var clock = Stopwatch.StartNew();
            check(await server.WelcomeAsync() == $$"""0 {"v":1,"client_id":"{{Id}}"}""", "discord: handshake with a Discord that starts late");
            check(await server.ReadAsync() == Set(1, ""","activity":{"state":"Playing together","timestamps":{"start":1800000000},"assets":{"large_image":"logo"},"party":{"size":[2,2]}}"""),
                  "discord: playing together, 2 of 2, with the time since the game started");
            await server.SendAsync(3, """{"are you":"there?"}""");
            check(await server.ReadAsync() == """4 {"are you":"there?"}""", "discord: PING gets its PONG");
            status.Show(DiscordState.PlayingTogether, began);
            status.Show(DiscordState.PlayingAlone);
            check(await server.ReadAsync() == Set(2, Alone), "discord: the same again is not sent, a change is");

            // Quick changes in a row: one update after the pause, and it is the last one.
            status.Show(DiscordState.BothInLobby);
            status.Show(DiscordState.PlayingAlone);
            status.Show(DiscordState.Waiting);
            status.Show(DiscordState.BothInLobby);
            check(await server.ReadAsync() == Set(3, Lobby), "discord: of quick changes only the last one arrives");
            check(clock.ElapsedMilliseconds > 750, "discord: two pauses between three updates");
            var more = server.ReadAsync();
            await Task.Delay(600);
            check(!more.IsCompleted, "discord: and nothing after it");

            // Turned off and on again.
            status.Clear();
            check(await more == Set(4, ""), "discord: clear");
            check(await server.ReadAsync() == "gone", "discord: with nothing to show no pipe stays open");
            using var again = new FakeDiscord(first);
            status.UpdateEvery = TimeSpan.FromMinutes(5);
            status.Show(DiscordState.Waiting);
            await again.WelcomeAsync();
            check(await again.ReadAsync() == Set(5, Waiting), "discord: turned on again, waiting in the lobby");
            status.Dispose();
            check(await again.ReadAsync() == Set(6, "") && await again.ReadAsync() == "gone", "discord: dispose clears at once, without the pause, and closes the pipe");
            status.Show(DiscordState.PlayingAlone);
            status.Dispose();
        }

        // The switch goes on again while Discord is still being told "off", and a second Discord is open.
        using (var status = Make())
        using (var server = new FakeDiscord(first))
        using (var second = new FakeDiscord(pipes + 1))
        {
            (status.UpdateEvery, status.AnswerWithin) = (TimeSpan.FromMinutes(5), Soon);
            status.Show(DiscordState.PlayingAlone);
            await server.WelcomeAsync();
            await server.ReadAsync();
            using var again = new FakeDiscord(first);
            Task visit = again.Pipe.WaitForConnectionAsync(), wrong = second.Pipe.WaitForConnectionAsync();
            status.Clear();
            await Task.Delay(100);  // its message waits in the pipe until it is read
            status.Show(DiscordState.PlayingAlone);
            check(await server.ReadAsync() == Set(2, "") && await server.ReadAsync() == "gone", "discord: off is said although it is on again");
            await Task.Delay(300);
            check(!wrong.IsCompleted, "discord: off and on again does not move the status to another Discord");
            check(!visit.IsCompleted, "discord: off and on again makes no new connection before the next update");
        }

        // Discord closes, restarts, says CLOSE or talks nonsense: the next one gets the status again.
        using (var status = Make())
        {
            status.Show(DiscordState.PlayingAlone);
            int nonce = 0;
            async Task Round(string what, Func<FakeDiscord, Task>? then)
            {
                using var server = new FakeDiscord(first);
                await server.WelcomeAsync();
                check(await server.ReadAsync() == Set(++nonce, Alone), "discord: shown " + what);
                if (then == null) return;
                await then(server);
                check(await server.ReadAsync() == "gone", "discord: hangs up on a Discord that " + what[7..]);
            }
            await Round("to a first Discord", null);
            await Round("after it was closed", null);
            await Round("again, says CLOSE", s => s.SendAsync(2, """{"code":4000,"message":"Invalid Client ID"}"""));
            await Round("again, claims 4 GB", s => s.SendAsync(1, uint.MaxValue, "x"));
            await Round("again, claims 64 KB and a byte", s => s.SendAsync(1, 64 * 1024 + 1, "x"));
            await Round("again, sends an unknown opcode", s => s.SendAsync(0x20505448, "TP/1.1"));
            // What Discord sends is taken out of the pipe and not understood: no JSON, nothing at all, a lot of it.
            await Round("again, not in JSON", async s =>
            {
                await s.SendAsync(1, "\0\"{[");
                await s.SendAsync(1, "");
                for (int i = 0; i < 50; i++) await s.SendAsync(1, new string('x', 64 * 1024));
                await s.SendAsync(2, "");
            });
        }

        // The first name belongs to something that never answers.
        using (var status = Make())
        using (var mute = new FakeDiscord(first))
        using (var other = new FakeDiscord(pipes + 9))
        {
            status.Show(DiscordState.PlayingAlone);
            await other.WelcomeAsync();
            check(await other.ReadAsync() == Set(1, Alone), "discord: a mute pipe is left for the next name");
        }
        // Its only place is taken, and it says to wait 20 s for it.
        using (var status = Make())
        using (CreateNamedPipeW(@"\\.\pipe\" + first, 3, 0, 1, 0, 0, 20_000, 0))
        using (var guest = new NamedPipeClientStream(".", first))
        using (var other = new FakeDiscord(pipes + 1))
        {
            guest.Connect(1000);
            var visit = other.Pipe.WaitForConnectionAsync();
            status.Show(DiscordState.PlayingAlone);
            check(await Task.WhenAny(visit, Task.Delay(5000)) == visit, "discord: a full pipe is left for the next name at once");
        }
        // It lets us in and then never reads: given up, and tried again.
        using (var status = Make())
        using (var stuck = new FakeDiscord(first))
        {
            status.Show(DiscordState.PlayingAlone);
            await stuck.WelcomeAsync();
            using var next = new FakeDiscord(first);
            await next.WelcomeAsync();
            check(await next.ReadAsync() == Set(2, Alone), "discord: one that never reads is given up");
        }
        // The window never waits for any of this.
        using (var stuck = new FakeDiscord(first))
        {
            var status = Make();
            status.AnswerWithin = TimeSpan.FromMinutes(1);
            status.Show(DiscordState.PlayingAlone);
            await stuck.Pipe.WaitForConnectionAsync().WaitAsync(Soon);
            var clock = Stopwatch.StartNew();
            status.Show(DiscordState.BothInLobby);
            status.Clear();
            status.Dispose();
            check(clock.Elapsed < TimeSpan.FromSeconds(5), "discord: no call waits for Discord");
        }
    }
}
