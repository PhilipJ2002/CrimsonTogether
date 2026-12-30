// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Buffers.Binary;
using System.IO.Pipes;
using System.Security.Principal;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace Cdmp.Launcher;

/// <summary>What others see in Discord. None = nothing.</summary>
internal enum DiscordState { None, Waiting, BothInLobby, PlayingTogether, PlayingAlone }

/// <summary>
/// "Crimson Together" under the player's name in Discord, told to the Discord program on this PC over its local pipe
/// (https://docs.discord.com/developers/topics/rpc.md). It never says the friend's name or the room code, and has no
/// join button. Use it on the window's thread; no method waits or throws. Without Discord nothing happens, and
/// when Discord starts or comes back later, it gets the status then. The status ends with the launcher.
/// </summary>
internal sealed class DiscordStatus : IDisposable
{
    /// <summary>The number of the owner's application "Crimson Together" at Discord. Public, not a secret. "" = no status.</summary>
    public const string AppId = "1587943591580536916";

    private const uint Handshake = 0, Frame = 1, Ping = 3, Pong = 4;
    private const int MaxFrame = 64 * 1024;  // the limit of Discord's own library

    // The tests shorten these.
    internal TimeSpan UpdateEvery = TimeSpan.FromSeconds(15);  // about as often as Discord takes one
    internal TimeSpan RetryEvery = TimeSpan.FromSeconds(15), AnswerWithin = TimeSpan.FromSeconds(5);

    private readonly string _appId, _pipes;
    private readonly SemaphoreSlim _wake = new(0);
    private volatile Status? _wanted;  // null = show nothing
    private volatile bool _disposed;
    private Task? _worker;
    private long _next;                // Environment.TickCount64: no update before it
    private int _nonce;

    private sealed record Status(string Line, long? Since, bool Both);

    public DiscordStatus() : this(AppId, "discord-ipc-") { }
    internal DiscordStatus(string appId, string pipes) => (_appId, _pipes) = (appId, pipes);

    /// <summary>False = there is no application yet: nothing is ever shown, so do not offer the switch.</summary>
    public bool Available => _appId.Length > 0;

    /// <summary>The state in the launcher's language, with the time since then when it is given. The same again costs nothing.</summary>
    public void Show(DiscordState state, DateTimeOffset? since = null)
    {
        if (!Available || _disposed) return;
        // Only the text is made here: the first JSON of a process takes up to 0.1 s, too long for the window's thread.
        var wanted = state == DiscordState.None ? null
            : new Status(L.T(Line(state)), since?.ToUnixTimeSeconds(), state is DiscordState.BothInLobby or DiscordState.PlayingTogether);
        if (wanted == _wanted) return;
        _wanted = wanted;
        _worker ??= Task.Run(WorkAsync);
        _wake.Release();
    }

    public void Clear() => Show(DiscordState.None);

    /// <summary>Takes the status away. If the launcher ends before that is sent, the closing pipe says the same.</summary>
    public void Dispose()
    {
        Clear();
        _disposed = true;
        _wake.Release();
    }

    /// <summary>The line under the name, in English: the key for L.T.</summary>
    internal static string Line(DiscordState state) => state switch
    {
        DiscordState.Waiting => "Waiting in the lobby",
        DiscordState.BothInLobby => "In the lobby",
        DiscordState.PlayingTogether => "Playing together",
        _ => "Playing alone",
    };

    private static readonly JsonSerializerOptions NoNulls = new() { DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull };
    private static string Json(object o) => JsonSerializer.Serialize(o, NoNulls);

    // ------------------------------------------------------------ the pipe, away from the window's thread

    private async Task WorkAsync()
    {
        while (!_disposed)
        {
            if (_wanted == null) { await _wake.WaitAsync(); continue; }
            // No new connection for each flip of the switch: Discord closes on those that come too often (code 4002).
            if (Pause > TimeSpan.Zero) { await _wake.WaitAsync(Pause); continue; }
            // Ten names, for more than one Discord on a PC; the first that answers is used.
            for (int i = 0; i < 10 && _wanted != null; i++)
            {
                try
                {
                    // Anonymous: whoever made the pipe learns nothing about the Windows account.
                    using var pipe = new NamedPipeClientStream(".", _pipes + i, PipeDirection.InOut, PipeOptions.Asynchronous, TokenImpersonationLevel.Anonymous);
                    await pipe.ConnectAsync(1);  // not 0: with 0 the other side says how long we wait for a place
                    await ServeAsync(pipe);
                    break;  // turned off; if it is on again by now, then in the same Discord
                }
                catch { }  // not running, running as administrator, closed, not a Discord: the next name, or later again
            }
            // shortcut: a Discord that starts later gets the status up to 15 s late, look more often if that is too late for someone.
            if (_wanted != null) await _wake.WaitAsync(RetryEvery);
        }
    }

    /// <summary>Keeps one Discord up to date. Returns when there is nothing to show any more, throws when Discord is gone.</summary>
    private async Task ServeAsync(NamedPipeClientStream pipe)
    {
        await SendAsync(pipe, Handshake, Json(new { v = 1, client_id = _appId }));
        using (var late = new CancellationTokenSource(AnswerWithin))
            if ((await ReceiveAsync(pipe, late.Token)).Op != Frame) throw new InvalidDataException();  // else READY; what it says about the player is not read

        var gone = new CancellationTokenSource();
        _ = ListenAsync(pipe, gone);
        Status? shown = null;
        while (_wanted is { } wanted)
        {
            if (wanted == shown) await _wake.WaitAsync(gone.Token);
            else if (Pause > TimeSpan.Zero) await _wake.WaitAsync(Pause, gone.Token);
            else
            {
                await SendAsync(pipe, Frame, Command(wanted));
                shown = wanted;
                _next = Environment.TickCount64 + (long)UpdateEvery.TotalMilliseconds;
            }
        }
        // At once, whatever the last update's time: the player turned it off. Without a status no pipe stays open.
        await SendAsync(pipe, Frame, Command(null));
    }

    /// <summary>How long until Discord takes the next update.</summary>
    private TimeSpan Pause => TimeSpan.FromMilliseconds(Math.Max(0, _next - Environment.TickCount64));

    /// <summary>SET_ACTIVITY; null = clear it.</summary>
    private string Command(Status? status) => Json(new
    {
        cmd = "SET_ACTIVITY",
        args = new
        {
            pid = Environment.ProcessId,  // the launcher's own: that is the application that talks to Discord
            activity = status == null ? null : new
            {
                state = status.Line,
                timestamps = status.Since is { } start ? new { start } : null,
                assets = new { large_image = "logo" },
                // Discord writes this as "(2 of 2)" after the line. No id and no secret: those are for invites.
                party = status.Both ? new { size = new[] { 2, 2 } } : null,
            },
        },
        nonce = $"{++_nonce}",
    });

    /// <summary>Empties the pipe, or it would fill up and Discord would wait for us; answers PING; ends with the connection.</summary>
    private async Task ListenAsync(NamedPipeClientStream pipe, CancellationTokenSource gone)
    {
        try
        {
            while (true)
            {
                var (op, body) = await ReceiveAsync(pipe, CancellationToken.None);
                if (op == Ping) await SendAsync(pipe, Pong, body);
                else if (op != Frame) break;  // CLOSE or nonsense
            }
        }
        catch { }  // Discord was closed, or we closed the pipe
        gone.Cancel();
    }

    private static async Task<(uint Op, byte[] Body)> ReceiveAsync(NamedPipeClientStream pipe, CancellationToken ct)
    {
        var head = new byte[8];
        await pipe.ReadExactlyAsync(head, ct);
        uint length = BinaryPrimitives.ReadUInt32LittleEndian(head.AsSpan(4));
        if (length > MaxFrame) throw new InvalidDataException();
        var body = new byte[length];
        await pipe.ReadExactlyAsync(body, ct);
        return (BinaryPrimitives.ReadUInt32LittleEndian(head), body);
    }

    private Task SendAsync(NamedPipeClientStream pipe, uint op, string json) => SendAsync(pipe, op, System.Text.Encoding.UTF8.GetBytes(json));

    private async Task SendAsync(NamedPipeClientStream pipe, uint op, byte[] body)
    {
        var frame = new byte[8 + body.Length];  // in one write: Discord does not put a split header together
        BinaryPrimitives.WriteUInt32LittleEndian(frame, op);
        BinaryPrimitives.WriteUInt32LittleEndian(frame.AsSpan(4), (uint)body.Length);
        body.CopyTo(frame, 8);
        using var late = new CancellationTokenSource(AnswerWithin);  // it may never read
        await pipe.WriteAsync(frame, late.Token);
    }
}
