// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace Cdmp.Launcher;

internal enum LobbyState
{
    /// <summary>Not open.</summary>
    Off,
    /// <summary>Open, no answer yet.</summary>
    Connecting,
    /// <summary>The connection works; the friend is not here.</summary>
    Waiting,
    /// <summary>The friend is here: <see cref="Lobby.Friend"/> is set.</summary>
    Together,
    /// <summary>The relay on the host's PC does not answer (lobby not open there, firewall, no network). Goes on trying by itself.</summary>
    NoAnswer,
    /// <summary>My place is taken: for a host somebody else hosts with this code, for a guest somebody else joined with it. Goes on trying by itself.</summary>
    CodeInUse,
}

/// <summary>
/// The lobby: while both launchers are open, each sees the other live, and both start the game together.
/// They meet in a side room of the relay (src/common/relay.h, frame version 1: one host, one guest) made from the
/// host's room code; the mod's own room has another id and is never touched. All members may be used from any
/// thread. The events come one after the other on a thread-pool thread, never on the caller's.
/// </summary>
/// <remarks>
/// Every message carries the whole state, so a lost one is repaired by the next. It is sealed (AES-256-GCM, the
/// sender's role bound in) and names the visit it comes from, the visit it answers and its number. Only a message
/// that answers this very visit counts: a recording from another evening, with the same code, does nothing, and a
/// restarted launcher is in after one round trip.
/// The countdown: at zero the guest promises to start (Locked, from here it cannot stop) and says so until it hears
/// the host. The host alone decides: with the promise in hand both start, without it nobody does. What is left: a
/// connection that dies around zero, before the guest has heard of that decision, starts only the host.
/// </remarks>
/// <param name="mine">What the friend sees of me first; change it later through <see cref="Mine"/>.</param>
internal sealed class Lobby(LobbyInfo mine) : IDisposable
{
    private const int SendMs = 2000, FastMs = 200;  // the state goes out this often: normally / around a countdown
    private const int SilentMs = 6000, GoneMs = 8000;  // the relay / the friend said nothing for this long
    private const int CountMs = 5000;
    private const int MinCountMs = 2000;  // a guest that hears of the countdown later than this has no time to stop it
    private const int DecideMs = 3000;  // how long after zero the host waits for the guest's promise
    private const int DeafMs = 2000;  // a guest that heard nothing for this long would not hear the host's decision either

    // src/common/relay.h
    private const byte HostRole = 1, GuestRole = 2, Data = 2, Leave = 3, Forward = 0x83;
    private const byte Ok = 0, RoomTaken = 1, RoomFull = 3;
    private const int Header = 13, NonceSize = 12, TagSize = 16;

    private enum Phase { None, Counting, Locked, Started, Stopped }

    /// <param name="From">The sender's visit; To = the visit it answers (0 = has heard nobody yet).</param>
    /// <param name="Info">null = goodbye.</param>
    private sealed record Message(ulong From, ulong To, ulong Number, LobbyInfo? Info, uint Count, Phase Phase, int LeftMs,
                                  int ToughnessNumber, string? Toughness);

    private sealed record View(LobbyState State, LobbyInfo? Friend, int? Seconds);

    /// <summary>Everything that starts anew with each Open.</summary>
    private sealed class Visit(string code, bool host)
    {
        public readonly bool Host = host;
        public readonly ulong Id = BitConverter.ToUInt64(RandomNumberGenerator.GetBytes(8));
        public readonly byte[] Room = Hash("cdmp-lobby-v1", code)[..8];  // like derive_room_secrets (src/common/room_code.cpp)
        public readonly AesGcm Aes = new(Hash("cdmp-lobby-key-v1", code), TagSize);
        public readonly CancellationTokenSource Closed = new();
        public System.Threading.Timer? Timer;
        public Socket? Socket;
        public ulong Sent;
        public long NextSend;

        public byte? Status;  // the relay's last answer
        public long Heard = Environment.TickCount64;
        public long? Refused;  // since when my place is taken
        public bool WasIn;

        public ulong Peer;
        public readonly Dictionary<ulong, ulong> Numbers = [];  // the last message of every visit of the friend that answered this one
        public LobbyInfo? Friend;
        public long FriendHeard;

        public uint Count, FriendCount;  // which countdown
        public Phase Phase, FriendPhase;
        public long PhaseSince, Zero;
        public int ToughnessNumber;  // which click: the host's last one, the last one this guest received
        public string? Toughness;
    }

    private readonly Lock _gate = new();
    private volatile Visit? _visit;
    private volatile View _view = new(LobbyState.Off, null, null);
    private LobbyInfo _mine = Clean(mine);
    private Task _events = Task.CompletedTask;

    /// <summary>State, Friend or CountdownSeconds is another than before.</summary>
    public event Action? Changed;
    /// <summary>
    /// Start my game now. Comes on both sides, once per countdown. A window that passes it on to its own thread looks at
    /// <see cref="State"/> there first: Off = the player left in between.
    /// </summary>
    public event Action? StartGame;
    /// <summary>Guest only: the host sent its "enemies you fight together" choice ("1", "1.5" or "2").</summary>
    public event Action<string>? ToughnessReceived;

    public LobbyState State => _view.State;
    /// <summary>What the friend's launcher says of itself, every value checked; null = not here.</summary>
    public LobbyInfo? Friend => _view.Friend;
    /// <summary>5, 4, 3, 2, 1, 0 (= about to start) while a countdown runs, else null.</summary>
    public int? CountdownSeconds => _view.Seconds;

    /// <summary>What the friend sees of me. Setting it sends it; taking Ready back stops a countdown.</summary>
    public LobbyInfo Mine
    {
        get { lock (_gate) return _mine; }
        set
        {
            lock (_gate)
            {
                value = Clean(value);
                if (value == _mine) return;
                _mine = value;
                if (_visit is not { } v) return;
                if (!value.Ready && v.Phase == Phase.Counting) Cancel(v);
                v.NextSend = 0;
                Step(v);
            }
        }
    }

    /// <summary>Goes into the lobby of this room code (any spelling RoomCode.Normalize takes) and stays, whatever the network does, until <see cref="Close"/>. Leaves the lobby it was in.</summary>
    /// <param name="relay">Model.Relay, "host:port".</param>
    public void Open(string relay, string code, bool host)
    {
        code = RoomCode.Normalize(code) ?? throw new ArgumentException("not a room code", nameof(code));
        lock (_gate)
        {
            Close();
            var v = _visit = new Visit(code, host);
            v.Timer = new System.Threading.Timer(_ => { lock (_gate) if (_visit == v) Step(v); });
            int colon = relay.LastIndexOf(':');
            // An address nobody can use is a relay that never answers.
            if (colon > 0 && ushort.TryParse(relay[(colon + 1)..], out var port)) Task.Run(() => RunAsync(v, relay[..colon], port));
            Step(v);
        }
    }

    /// <summary>Leaves at once and tells the friend. Safe to call at any time; does not wait for anything.</summary>
    public void Close()
    {
        lock (_gate)
        {
            if (_visit is not { } v) return;
            for (int i = 0; i < 2; i++) SendState(v, v.Peer, null);  // twice: one may be lost
            for (int i = 0; i < 2; i++) Send(v, Frame(v, Leave, []));
            _visit = null;
            v.Closed.Cancel();
            v.Aes.Dispose();
            v.Timer?.Dispose();
            Show(new View(LobbyState.Off, null, null));
        }
    }

    public void Dispose() => Close();

    /// <summary>Host only: begins the countdown on both sides. False = not now (guest, one of the two not ready, already counting).</summary>
    public bool StartTogether()
    {
        lock (_gate)
        {
            if (_visit is not { Host: true, Friend.Ready: true } v || !_mine.Ready || v.Phase == Phase.Counting) return false;
            v.Count = BitConverter.ToUInt32(RandomNumberGenerator.GetBytes(4));
            v.Zero = Environment.TickCount64 + CountMs;
            Enter(v, Phase.Counting);
            Step(v);
            return true;
        }
    }

    /// <summary>Either side, until zero: nobody's game starts. Does nothing without a countdown.</summary>
    public void StopCountdown()
    {
        lock (_gate)
        {
            if (_visit is not { Phase: Phase.Counting } v) return;
            Cancel(v);
            Step(v);
        }
    }

    /// <summary>Host only, while the friend is here: offers my choice of enemy toughness ("1", "1.5" or "2").</summary>
    public void SendToughness(string value)
    {
        lock (_gate)
        {
            if (_visit is not { Host: true, Friend: not null } v || !IsToughness(value)) return;
            v.ToughnessNumber = RandomNumberGenerator.GetInt32(int.MaxValue);
            v.Toughness = value;
            v.NextSend = 0;
            Step(v);
        }
    }

    /// <summary>Looks at the clock and does what is due. Everything that happens ends here; _gate is held.</summary>
    private void Step(Visit v)
    {
        long now = Environment.TickCount64;
        if (v.Friend != null && now - v.FriendHeard >= GoneMs) Gone(v);
        if (v.Phase == Phase.Counting && now >= v.Zero)
        {
            if (!v.Host) Enter(v, now - v.FriendHeard < DeafMs ? Phase.Locked : Phase.Stopped);
            else if (v.FriendCount == v.Count && v.FriendPhase == Phase.Locked) Start(v);
            else if (now >= v.Zero + DecideMs) Cancel(v);
        }

        bool counting = v.Phase is Phase.Counting or Phase.Locked;
        if (now >= v.NextSend)
        {
            // The last word of a countdown is said often too: the friend waits for it.
            v.NextSend = now + (counting || now - v.PhaseSince < DecideMs ? FastMs : SendMs);
            // The Join keeps my place, asks for it again after a relay restart, and its answer shows that the relay is there.
            var join = RelayPing.Request(v.Room);
            join[Header] = v.Host ? HostRole : GuestRole;
            Send(v, join);
            SendState(v, v.Peer, _mine);
        }

        var state = v.Friend != null ? LobbyState.Together
            : now - v.Heard >= SilentMs ? LobbyState.NoAnswer
            // My own place from before a crash or a network change is freed after 3 s, from another address after 15 s.
            : v.Refused is { } since ? now - since >= (v.WasIn ? 16000 : 5000) ? LobbyState.CodeInUse : LobbyState.Connecting
            : v.Status != null ? LobbyState.Waiting : LobbyState.Connecting;
        Show(new View(state, v.Friend, counting ? (int)Math.Max(0, (v.Zero - now + 999) / 1000) : null));

        long wait = v.NextSend - now;
        if (counting && v.Zero > now) wait = Math.Min(wait, (v.Zero - now - 1) % 1000 + 1);  // the next full second
        v.Timer!.Change(Math.Max(1, wait), Timeout.Infinite);
    }

    private async Task RunAsync(Visit v, string host, int port)
    {
        var buffer = new byte[2048];
        while (!v.Closed.IsCancellationRequested)
        {
            try
            {
                using var socket = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);  // the relay speaks IPv4 only
                using var silent = CancellationTokenSource.CreateLinkedTokenSource(v.Closed.Token);
                silent.CancelAfter(SilentMs);
                await socket.ConnectAsync(host, port, silent.Token);
                lock (_gate)
                {
                    if (_visit != v) return;
                    v.Socket = socket;
                    v.Status = null;
                    v.NextSend = 0;
                    Step(v);
                }
                while (true)
                {
                    int n = await socket.ReceiveAsync(buffer, silent.Token);
                    silent.CancelAfter(SilentMs);
                    lock (_gate)
                    {
                        if (_visit != v) return;
                        Step(v);  // first what the clock says: after sleep an old message must not start a game
                        Receive(v, buffer.AsSpan(0, n));
                        Step(v);
                    }
                }
            }
            catch (Exception)
            {
                // Silence, no network, no such host, nobody listening: a new socket in a moment, whatever it was. The old one
                // may belong to a network this PC has left.
            }
            await Task.Delay(SendMs, v.Closed.Token).ContinueWith(_ => { });  // cancelled = closed, the loop ends
        }
    }

    private void Receive(Visit v, ReadOnlySpan<byte> d)
    {
        if (RelayPing.IsAnswer(d, v.Room))
        {
            if (d[Header] > RoomFull) return;  // the relay itself is full: as good as no answer
            v.Heard = Environment.TickCount64;
            v.Refused = d[Header] is RoomTaken or RoomFull ? v.Refused ?? v.Heard : null;
            if (d[Header] == Ok && v.Status != Ok) (v.WasIn, v.NextSend) = (true, 0);  // just got in: say hello
            v.Status = d[Header];
        }
        else if (Unseal(v, d) is { } m)
        {
            v.Heard = Environment.TickCount64;
            Apply(v, m);
        }
    }

    private void Apply(Visit v, Message m)
    {
        if (m.Number <= v.Numbers.GetValueOrDefault(m.From)) return;  // doubled, overtaken or replayed
        if (m.To != v.Id)
        {
            // Does not know me yet, or a recording: the answer costs nothing, and only a living launcher can use it.
            SendState(v, m.From, _mine);
            return;
        }
        if (m.From != v.Peer)
        {
            if (m.Info == null) return;  // the late goodbye of a launcher that is back already
            // Restarted, or back after another one with this code was here (a second PC, the launcher opened twice).
            Gone(v);  // what the other one agreed to is forgotten
            v.Peer = m.From;
            v.Toughness = null;
            if (v.Numbers.Count >= 1000) v.Numbers.Clear();
        }
        long now = Environment.TickCount64;
        v.Numbers[m.From] = m.Number;
        v.FriendHeard = now;

        bool same = m.Count == v.Count;
        (v.FriendCount, v.FriendPhase) = (m.Count, m.Phase);
        if (same && m.Phase == Phase.Stopped) Cancel(v);
        if (!v.Host)
        {
            long zero = now + Math.Clamp(m.LeftMs, 0, CountMs);
            if (m.Phase == Phase.Counting && !same)
            {
                v.Count = m.Count;
                v.Zero = zero;
                Enter(v, _mine.Ready && m.LeftMs >= MinCountMs ? Phase.Counting : Phase.Stopped);
            }
            else if (m.Phase == Phase.Counting && v.Phase == Phase.Counting)
                // This message was faster than the first. Whatever the host says, there is time to stop.
                v.Zero = Math.Max(v.PhaseSince + MinCountMs, Math.Min(v.Zero, zero));
            else if (same && m.Phase == Phase.Started && v.Phase == Phase.Locked) Start(v);

            if (m.ToughnessNumber != v.ToughnessNumber && IsToughness(m.Toughness))
            {
                v.ToughnessNumber = m.ToughnessNumber;
                Raise(() => { if (_visit == v) ToughnessReceived?.Invoke(m.Toughness!); });
            }
        }

        if (m.Info == null) Gone(v);
        else
        {
            if (v.Friend == null) v.NextSend = 0;  // so that the friend sees me too without waiting
            v.Friend = Clean(m.Info);
        }
    }

    private static void Gone(Visit v)
    {
        v.Friend = null;
        Cancel(v);
    }

    private static void Cancel(Visit v)
    {
        if (v.Phase is Phase.Counting or Phase.Locked) Enter(v, Phase.Stopped);
    }

    private void Start(Visit v)
    {
        Enter(v, Phase.Started);
        Raise(() => { if (_visit == v) StartGame?.Invoke(); });
    }

    private static void Enter(Visit v, Phase phase)
    {
        v.Phase = phase;
        v.PhaseSince = Environment.TickCount64;
        v.NextSend = 0;
    }

    private void Show(View view)
    {
        if (view == _view) return;
        _view = view;
        Raise(() => Changed?.Invoke());
    }

    /// <summary>In order, and never under _gate: a handler may call back or wait for a thread that does.</summary>
    private void Raise(Action e) => _events = _events.ContinueWith(_ => e(), TaskScheduler.Default);

    private static void SendState(Visit v, ulong to, LobbyInfo? info)
    {
        if (v.Status != Ok) return;  // not in the room: the relay would drop it
        var m = new Message(v.Id, to, ++v.Sent, info, 0, Phase.None, 0, 0, null);
        // The countdown and the toughness are between me and the friend I know, not for a launcher that just came.
        if (to == v.Peer)
            m = m with
            {
                Count = v.Count, Phase = v.Phase, LeftMs = (int)Math.Max(0, v.Zero - Environment.TickCount64),
                ToughnessNumber = v.ToughnessNumber, Toughness = v.Toughness,
            };
        var plain = JsonSerializer.SerializeToUtf8Bytes(m);
        var box = new byte[NonceSize + plain.Length + TagSize];
        RandomNumberGenerator.Fill(box.AsSpan(0, NonceSize));
        v.Aes.Encrypt(box.AsSpan(0, NonceSize), plain, box.AsSpan(NonceSize, plain.Length), box.AsSpan(NonceSize + plain.Length),
                      [v.Host ? HostRole : GuestRole]);
        Send(v, Frame(v, Data, box));
    }

    private static Message? Unseal(Visit v, ReadOnlySpan<byte> d)
    {
        if (d.Length < Header + NonceSize + TagSize || d[4] != Forward) return null;
        var box = d[Header..];
        var plain = new byte[box.Length - NonceSize - TagSize];
        try
        {
            v.Aes.Decrypt(box[..NonceSize], box[NonceSize..^TagSize], box[^TagSize..], plain, [v.Host ? GuestRole : HostRole]);
            return JsonSerializer.Deserialize<Message>(plain);
        }
        catch (Exception e) when (e is CryptographicException or JsonException) { return null; }
    }

    private static byte[] Frame(Visit v, byte type, byte[] body) => [(byte)'C', (byte)'D', (byte)'R', 1, type, .. v.Room, .. body];

    private static void Send(Visit v, byte[] frame)
    {
        try { v.Socket?.Send(frame); }
        catch (Exception e) when (e is SocketException or ObjectDisposedException) { }  // no network just now: the next one comes soon
    }

    private static byte[] Hash(string label, string code) => SHA256.HashData(Encoding.ASCII.GetBytes(label + code));

    private static bool IsToughness(string? s) => s is "1" or "1.5" or "2";

    /// <summary>Every value cut to what it may be: the friend's come from the network, mine from a settings file.</summary>
    private static LobbyInfo Clean(LobbyInfo i)
    {
        static string Word(string? s) => s is { Length: <= 24 } && s.All(c => char.IsAsciiLetterOrDigit(c) || c is '.' or '-' or '+') ? s : "";
        return i with
        {
            Name = Ini.CleanName(i.Name ?? ""),
            LauncherVersion = Word(i.LauncherVersion),
            ModVersion = Word(i.ModVersion),
            ModId = Word(i.ModId),
            PingMs = i.PingMs is >= 0 and < 10000 ? i.PingMs : null,
            EnemyHpScale = IsToughness(i.EnemyHpScale) ? i.EnemyHpScale : "1.5",
            Game = Enum.IsDefined(i.Game) ? i.Game : GameRun.Closed,
        };
    }
}
