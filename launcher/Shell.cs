// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.ComponentModel;
using System.Windows;
using System.Windows.Threading;

namespace Cdmp.Launcher;

/// <summary>Everything the window can show; Screens/ has a control for each (MainWindow.Pages).</summary>
internal enum Screen
{
    Home, HomeFirst, HomeFriend, GameMissing, NoLine, NoLink,
    Join, Host, HostFirst, Here, HereWait, HereFriend, Problem, Ready, Countdown, Playing, PlayingAlone,
    Coop, ThisPC, Licences,
}

/// <summary>
/// What the screens stand on: the model, the lobby, and which screen is shown. A screen follows the state, not the click.
/// It is the DataContext of the window and of every screen. PropertyChanged always means "anything may be new", so
/// {Binding Model.GameVersion} and {Binding Settings.Voice} stay true as well. Use it on the window's thread only.
/// </summary>
internal sealed partial class Shell : INotifyPropertyChanged, IDisposable
{
    private readonly Dispatcher _ui = Dispatcher.CurrentDispatcher;
    private readonly DiscordStatus _discord;
    private readonly Lobby _lobby;
    private Screen? _page;  // chosen in the title bar or on This PC; null = what the state says
    private bool _joining, _noLine, _connected, _starting, _alone;
    private (object? Mine, object? Theirs) _choices;
    private DateTimeOffset? _playingSince;

    public event PropertyChangedEventHandler? PropertyChanged;

    public Shell(Model model, DiscordStatus discord)
    {
        (Model, _discord) = (model, discord);
        Checks = LobbyChecks.Compare(model.Info(false), null, IsHost);
        _lobby = new Lobby(model.Info(false));
        model.Changed += Update;
        // The lobby speaks on its own thread. What it says is read when the window gets to it: by then the player may have left.
        _lobby.Changed += () => _ui.BeginInvoke(() => Hear(_lobby.State, _lobby.Friend, _lobby.CountdownSeconds));
        _lobby.StartGame += () => _ui.BeginInvoke(() => { if (_lobby.State != LobbyState.Off) _ = StartGameAsync(); });
        _lobby.ToughnessReceived += value => _ui.BeginInvoke(() => Model.UseToughness(value));
    }

    public void Dispose()
    {
        _newsEnds?.Stop();
        _lookEnds?.Stop();
        _lobby.Dispose();
        if (!_starting) Model.Close();
        _discord.Dispose();
    }

    public Model Model { get; }
    public Settings Settings => Model.Settings;

    // ------------------------------------------------------------ the lobby, as last heard

    public LobbyState LobbyState { get; private set; }
    /// <summary>What the friend's launcher says of itself; null = not here.</summary>
    public LobbyInfo? Friend { get; private set; }
    /// <summary>5 to 0 while the countdown runs, else null. At 0 nobody can stop it any more.</summary>
    public int? Seconds { get; private set; }
    /// <summary>I pressed "I am ready".</summary>
    public bool Ready { get; private set; }
    /// <summary>The six checks as this PC sees them, in the order of CheckKind.</summary>
    public LobbyCheck[] Checks { get; private set; }
    /// <summary>I am the sun; false = the moon.</summary>
    public bool IsHost => Settings.Host;
    /// <summary>A lobby is open and shown: the first tab is "Lobby", the settings say "Your lobby stays open".</summary>
    public bool InLobby => LobbyState != LobbyState.Off && PlayScreen is not (Screen.NoLink or Screen.Join);
    /// <summary>"I am ready" may be pressed. A mod that is off or a running game is no reason: ReadyAsync asks then.</summary>
    public bool CanReady => Seconds == null && !Checks.Any(c => c.Blocks)
        && (Model.StartProblem == "" || Model.ModState == ModState.Off || Model.GameRun == GameRun.Running);

    /// <summary>What the lobby says. Also the way in for invented data (launcher.tests/Shots.cs).</summary>
    internal void Hear(LobbyState state, LobbyInfo? friend, int? seconds)
    {
        Notice(state, friend, seconds);
        (LobbyState, Friend, Seconds) = (state, friend, seconds);
        if (state is LobbyState.Waiting or LobbyState.Together or LobbyState.CodeInUse)
        {
            if (!_connected && !IsHost) _ = Model.PingAsync();
            _connected = true;
        }
        if (IsHost) Model.PingMs = friend?.PingMs;
        if (friend != null) Model.Met(friend.Name);
        if (seconds != null)
        {
            // Both see the countdown and can stop it, whatever they were looking at.
            _page = null;
            Dialog?.Close(false);
        }
        Update();
    }

    private void Update()
    {
        // The VPN is there now: on with what the player wanted. Or it went: then the friend's address is a stranger's on the internet.
        // Not while they play: the game is on the same line, and the lobby may only be behind it.
        if (_noLine ? Model.Line != null : !IsHost && LobbyState != LobbyState.Off && Model is { Line: null, GameRun: GameRun.Closed } && !_starting)
        {
            Enter();
            return;
        }
        if (LobbyState == LobbyState.Off) (Model.PingMs, Model.Pinged) = (null, false);  // an answer that came after the lobby was left
        if (Model.GameRun == GameRun.Closed) _playingSince = null;
        else _playingSince ??= DateTimeOffset.Now;
        if (Model.GameRun == GameRun.Closed && !_starting) _alone = false;

        // A change of what both compare takes "ready" back, here and, by the same rule, at the friend's.
        // While the friend is away it stays at what each saw last of the other, so that a change in between counts too.
        var choices = Friend == null ? _choices : (Choices(Model.Info(false)), Choices(Friend));
        bool changed = _choices.Theirs != null && choices.Item2 != null && !choices.Equals(_choices);
        if (changed) NoticeChange(mine: !choices.Item1!.Equals(_choices.Mine));
        _choices = choices;
        Checks = LobbyChecks.Compare(Model.Info(false), Friend, IsHost);
        if (changed || Model.StartProblem != "" || Model.GameRun != GameRun.Closed || Checks.Any(c => c.Blocks)) Ready = false;
        _lobby.Mine = Model.Info(Ready);

        _discord.Show(!Settings.ShowOnDiscord ? DiscordState.None
            : Model.GameRun != GameRun.Closed ? (_alone && Friend == null) || !InLobby ? DiscordState.PlayingAlone : DiscordState.PlayingTogether
            : !InLobby ? DiscordState.None : Friend != null ? DiscordState.BothInLobby : DiscordState.Waiting, _playingSince);
        PropertyChanged?.Invoke(this, new(null));
    }

    private static object? Choices(LobbyInfo? i) => i == null ? null : (i.ShareStory, i.EnemyHpScale, i.Voice);

    // ------------------------------------------------------------ what the players do

    /// <summary>I host: opens the lobby of my own code.</summary>
    public void OpenLobby()
    {
        Model.Host();
        Enter();
    }

    /// <summary>I join with the invite in the text; null = the same friend as last time. False = no invite in it.</summary>
    public bool JoinLobby(string? text = null)
    {
        if (!Model.Join(text ?? Settings.JoinCode ?? "")) return false;
        _joining = true;
        Enter();
        return true;
    }

    /// <summary>Goes in anew with the code of my role: "Try again", and after a new code of my own. Without a network to the friend it waits for one.</summary>
    public void Enter()
    {
        _noLine = Model.Line == null;
        if (!_noLine && IsHost && !Settings.ToldFirewall)
        {
            _ = TellFirewallAsync();
            return;
        }
        (_page, _connected, Ready) = (null, false, false);
        (Model.PingMs, Model.Pinged) = (null, false);
        NoticeEntered();
        _lobby.Mine = Model.Info(false);
        if (_noLine) _lobby.Close();
        else _lobby.Open(Model.Relay, Model.LobbyCode!, IsHost);
        if (IsHost && !_noLine) _ = Model.OpenRelayAsync();  // the lobby keeps trying until it is there
        Hear(_lobby.State, null, null);
    }

    /// <summary>Windows asks as soon as the relay starts for the first time: who does not expect that presses Cancel, and is never asked again.</summary>
    private async Task TellFirewallAsync()
    {
        if (!await Ask(Questions.FirewallAsks())) return;
        Settings.ToldFirewall = true;
        Model.Save();
        Enter();
    }

    /// <summary>A new code of my own. The old one stops working, so the lobby opens anew.</summary>
    public void NewCode()
    {
        Model.NewCode();
        if (LobbyState != LobbyState.Off) Enter();
    }

    /// <summary>Out of the lobby, or out of Join, to the start; toCode = only back to the field for the code.</summary>
    public void Leave(bool toCode = false)
    {
        _lobby.Close();
        (_page, _joining, _noLine, Ready) = (null, toCode, false, false);
        Hear(LobbyState.Off, null, null);
    }

    /// <summary>"I am ready". Asks first when this PC could not start now.</summary>
    public async Task ReadyAsync()
    {
        if (!await CouldStartAsync() || !CanReady || Model.StartProblem != "" || LobbyState == LobbyState.Off) return;
        Ready = true;
        Update();
    }

    /// <summary>What the player can settle in a small window: the mod is off, the game already runs. False = it stays so.</summary>
    private async Task<bool> CouldStartAsync()
    {
        if (Model.ModState == ModState.Off && !(await Ask(Questions.ModIsOff()) && await Tell(L.T("The mod could not be turned on"), Model.TurnOnAsync()))) return false;
        if (Model.GameRun != GameRun.Running) return true;
        await Ask(Questions.GameIsRunning());
        return false;
    }

    public void NotReady()
    {
        Ready = false;
        Update();
    }

    /// <summary>Host only: the 5 seconds on both PCs. False = not now.</summary>
    public bool StartTogether() => _lobby.StartTogether();
    public void StopCountdown()
    {
        _iStopped = true;
        _lobby.StopCountdown();
    }
    /// <summary>Host only: "Send mine to Mika".</summary>
    public void SendToughness() => _lobby.SendToughness(Settings.EnemyHpScale);

    /// <summary>"Start without them in the lobby": only my game, no countdown.</summary>
    public async Task StartAloneAsync()
    {
        if (!await CouldStartAsync()) return;
        _alone = true;
        await StartGameAsync();
    }

    private async Task StartGameAsync()
    {
        // Between the last second and the start the mod may have to be copied: no way back to "ready" in between.
        // And no news: on a busy PC the end of the countdown is heard first, which looks like a start that failed.
        (_starting, Happened) = (true, null);
        Update();
        await Tell(L.T("The game did not start"), Model.StartAsync());
        _starting = false;
        Update();
    }

    /// <summary>Waits for something the player asked for, and says so when it did not work. True = it did.</summary>
    public async Task<bool> Tell(string failed, Task<Outcome> work)
    {
        var done = await work;
        if (!done.Ok) _ = Ask(new Dialog { Title = failed, Content = done.Text, Yes = L.T("All right") });
        return done.Ok;
    }

    // ------------------------------------------------------------ which screen

    public Screen Screen => Seconds != null ? Screen.Countdown : _page ?? PlayScreen;

    /// <summary>What the first tab shows, whatever is shown now.</summary>
    public Screen PlayScreen =>
        LobbyState == LobbyState.Off ?
            _noLine ? Screen.NoLine
            : _joining ? Screen.Join
            : Model.GameFolder == null ? Screen.GameMissing
            : Settings.FriendName == "" ? Screen.HomeFirst
            : IsHost ? Screen.Home : Screen.HomeFriend
        : _starting || Model.GameRun != GameRun.Closed ? _alone && Friend == null ? Screen.PlayingAlone : Screen.Playing
        : LobbyState == LobbyState.NoAnswer && !_connected ? Screen.NoLink
        : Friend == null ?
            // Without a host there is no lobby to be in: Join says whether it is looked for, not there, or the connection is gone.
            !IsHost ? Screen.Join
            // This friend was here with this very invite, so there is nothing to send.
            : Model.FriendHasInvite ? Screen.Host : Screen.HostFirst
        : Checks.Any(c => c.Blocks) ? Screen.Problem
        : !Ready ? IsHost ? Screen.Here : Screen.HereFriend
        : Friend.Ready ? Screen.Ready : Screen.HereWait;

    /// <summary>Coop, ThisPC, Licences, or Join: the other screens come by themselves.</summary>
    public void Show(Screen page)
    {
        if (Seconds != null) return;
        Dialog?.Close(false);
        if (page == Screen.Join) (_page, _joining) = (null, true);
        else _page = page is Screen.Coop or Screen.ThisPC or Screen.Licences ? page : null;
        if (_page == null) NewsSeen();
        Update();
    }

    /// <summary>One step back: from the licences to This PC, from the settings to the lobby or the start.</summary>
    public void Back() => Show(_page == Screen.Licences ? Screen.ThisPC : PlayScreen);

    // ------------------------------------------------------------ questions

    /// <summary>The small window over the launcher, null = none.</summary>
    public Dialog? Dialog { get; private set; }

    /// <summary>Shows a small window and waits for the answer: true = the gold button. One at a time: an older one counts as answered with no.</summary>
    public async Task<bool> Ask(Dialog dialog)
    {
        Dialog?.Close(false);
        Dialog = dialog;
        PropertyChanged?.Invoke(this, new(null));
        bool yes = await dialog.Answer;
        if (Dialog == dialog) Dialog = null;
        PropertyChanged?.Invoke(this, new(null));
        return yes;
    }

    // ------------------------------------------------------------ names in sentences

    /// <summary>{friend} of BUILD.md 5: a name of up to 12 letters stands in sentences, a longer one only under the medallion.</summary>
    public string FriendShort => Names.Friend(FriendName);
    /// <summary>{Friend}: the same at the start of a sentence.</summary>
    public string FriendStart => Names.FriendFirst(FriendName);
    /// <summary>{you}, or null when the name is too long for a sentence.</summary>
    public string? YouShort => Names.Short(Model.Name);
    /// <summary>The whole name: the friend here, or the last one; "" = nobody yet.</summary>
    public string FriendName => Friend?.Name ?? Settings.FriendName;

    // ------------------------------------------------------------ what is watched all the time

    /// <summary>For the footer and the checks: this PC once, then the network and the connection while the launcher is open.</summary>
    // shortcut: the connection is asked again on a clock, let the lobby measure it from its own messages if the few packets ever matter
    public async Task WatchAsync()
    {
        await Model.RefreshAsync();
        while (!_ui.HasShutdownStarted)
        {
            if (IsHost && LobbyState == LobbyState.NoAnswer) await Model.OpenRelayAsync();  // it was stopped, also during the game
            if (Model.GameRun == GameRun.Closed)  // else the game has the line for itself
            {
                await Model.LookForLineAsync();
                if (!IsHost && LobbyState != LobbyState.Off) await Model.PingAsync();
            }
            await Task.Delay(5000);
        }
    }
}

/// <summary>The questions that more than one screen asks.</summary>
internal static class Questions
{
    public static Dialog ModIsOff() => new()
    {
        Title = L.T("The mod is off. Turn it on?"), Yes = L.T("Turn it on"), No = L.T("Leave it off"),
        Content = L.T("You can only play together with the mod. Without it the game starts for you alone."),
    };

    // Windows 10 and older 11 have the boxes, newer ones only the two buttons.
    public static Dialog FirewallAsks() => new()
    {
        Title = L.T("Windows will ask you once"), Yes = L.T("All right"), No = L.T("Not now"),
        Content = L.T("Your friend connects straight to this PC. So Windows asks whether Crimson Together may use the network.\n\n"
            + "Press Allow (or Allow access). If there are boxes for private and public networks, tick both: a VPN mostly counts as public."),
    };

    public static Dialog GameIsRunning() => new()
    {
        Title = L.T("Crimson Desert is already running"), Yes = L.T("All right"),
        Content = L.T("Close the game first. Then you can start together."),
    };
}
