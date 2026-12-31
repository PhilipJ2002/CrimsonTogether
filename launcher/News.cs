// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows.Threading;
using Cdmp.Launcher.Screens;

namespace Cdmp.Launcher;

/// <summary>One line of the lobby, with at most one button after it.</summary>
internal sealed record News(NoteKind Kind, string Text, string? Button = null, Action? Press = null);

/// <summary>What the lobby has to tell in words: what just happened, what is not as it should be, and the button that solves it.</summary>
internal sealed partial class Shell
{
    /// <summary>What only tells what happened goes after this long, but never unseen behind the settings.</summary>
    internal static TimeSpan NewsStay = TimeSpan.FromSeconds(8);
    /// <summary>The host's launcher answers within a moment: before that "nobody is here" would only flash up.</summary>
    internal static TimeSpan LookFor = TimeSpan.FromSeconds(3);
    /// <summary>For the host: long enough for the friend to press Join, before the firewall is brought up.</summary>
    internal static TimeSpan WaitFor = TimeSpan.FromSeconds(45);

    private DispatcherTimer? _newsEnds, _lookEnds;
    private bool _wasHere;  // the friend, since this lobby was opened
    private bool _left;  // and went by themselves; the host's relay ends soon after that
    private bool _iStopped;

    /// <summary>Something that happened a moment ago; null = nothing.</summary>
    public News? Happened { get; private set; }

    /// <summary>After a while still nobody.</summary>
    public bool Nobody { get; private set; }

    /// <summary>The friend's game is open, mine is not.</summary>
    public bool TheyPlay => Friend is { Game: not GameRun.Closed } && Model.GameRun == GameRun.Closed;

    /// <summary>The one line of news in the lobby; null = nothing new, and nothing the player should know.</summary>
    public News? News => LobbyState switch
    {
        LobbyState.NoAnswer => ConnectionGone,
        LobbyState.CodeInUse => new(NoteKind.Bad, L.T("Somebody hosts with your code already. Is the launcher open twice?")),
        _ => Happened ?? Standing(),
    };

    /// <summary>Under the code field, while the launcher looks for the host.</summary>
    public News Looking => LobbyState switch
    {
        LobbyState.NoAnswer when _left => Left,
        LobbyState.NoAnswer => ConnectionGone with { Button = L.T("Stop"), Press = StopLooking },
        LobbyState.CodeInUse => new(NoteKind.Bad, L.T("Somebody else has joined already. Is the launcher open twice?"), L.T("Try again"), Enter),
        LobbyState.Waiting when _wasHere => Left,
        LobbyState.Waiting when Nobody => new(NoteKind.Bad, L.F("Nobody has this lobby open. Ask {0} to press Open the lobby.", FriendShort), L.T("Try again"), Enter),
        _ => new(NoteKind.Wait, L.T("Looking for the lobby"), L.T("Stop"), StopLooking),
    };

    private News Left => new(NoteKind.Wait, L.F("{0} left the lobby. Looking for it again.", FriendStart), L.T("Stop"), StopLooking);

    private static News ConnectionGone => new(NoteKind.Wait, L.T("The connection is gone. Trying again."));

    private News? Standing()
    {
        // Nobody can come in: that is why they are not here.
        if (IsHost && Friend == null && Model.Line == null) return new(NoteKind.Bad, L.F("{0} cannot reach this PC any more. Is the VPN on?", FriendStart));
        if (IsHost && Friend == null && Model.FirewallBlocks) return new(NoteKind.Bad, L.F("The Windows firewall keeps {0} out. Press Change settings there, then tick private and public.", FriendShort), L.T("Open the firewall"), OpenFirewall);
        // My own PC first. With the friend here Problem has a row for it.
        if (Friend == null && Checks.FirstOrDefault(c => c.Blocks) is { } bad) return Of(bad, NoteKind.Bad);
        if (Model is { StartProblem: { Length: > 0 } problem, ModState: ModState.ForeignLoader }) return new(NoteKind.Bad, problem, L.T("This PC and help"), () => Show(Screen.ThisPC));
        if (Checks.FirstOrDefault(c => c is { Fine: false, Title: "", Text: not "" }) is { } odd) return Of(odd, NoteKind.None);
        if (IsHost && Friend == null && Nobody && !_wasHere) return new(NoteKind.None, L.F("{0} gets no answer? You both need the newest version. Then the firewall: private and public.", FriendStart), L.T("Open the firewall"), OpenFirewall);
        return Friend != null && Settings.ShareStory && Friend.ShareStory ? new(NoteKind.Good, L.T("Quests are shared. Both saves are backed up first.")) : null;
    }

    private void OpenFirewall() => _ = Tell(L.T("The firewall did not open"), Task.FromResult(Model.OpenFirewall()));

    private News Of(LobbyCheck c, NoteKind kind)
    {
        var button = ButtonOf(c);
        return new(kind, $"{c.Title} {c.Text}".Trim(), button?.Label, button?.Press);
    }

    /// <summary>The one button that solves a check, and what it does; null = nothing to press on this PC.</summary>
    public (string Label, Action Press)? ButtonOf(LobbyCheck c) => c.Action switch
    {
        CheckAction.ShowLauncherFile => (L.T("Show the file"), () => _ = Tell(L.T("The file could not be shown"), Task.FromResult(Model.ShowLauncherFile()))),
        CheckAction.OpenSteam => (L.T("Open Steam"), () => _ = Tell(L.T("Steam did not open"), Task.FromResult(Model.Open(Game.LibraryUrl)))),
        CheckAction.PickGameFolder => (L.T("This PC and help"), () => Show(Screen.ThisPC)),
        CheckAction.TurnMySharingOff => (L.T("Turn mine off"), () => Change(s => s.ShareStory = false)),
        // Not at once: it changes the player's own save, and the page says how.
        CheckAction.TurnMySharingOn => (L.T("Co-op settings"), () => Show(Screen.Coop)),
        CheckAction.SendMyToughness => (Names.Short(FriendName) is { } name ? L.F("Send mine to {0}", name) : L.T("Send mine"), SendToughness),
        CheckAction.UseTheirToughness => (L.T("Take it over"), () => { if (Friend != null) Model.UseToughness(Friend.EnemyHpScale); }),
        CheckAction.TurnMyVoiceOff => (L.T("Turn mine off"), () => Change(s => s.Voice = false)),
        CheckAction.TurnMyVoiceOn => (L.T("Turn mine on"), () => Change(s => s.Voice = true)),
        _ => null,
    };

    private void Change(Action<Settings> how)
    {
        how(Settings);
        Model.Save();
    }

    /// <summary>Out of the lobby that did not open, back to the code.</summary>
    public void StopLooking() => Leave(toCode: true);

    // ------------------------------------------------------------ what happens

    /// <summary>A lobby is opened: nothing has happened in it yet. Like Hear also for invented data.</summary>
    internal void NoticeEntered()
    {
        (Friend, Seconds, Happened, _wasHere, _left, Nobody) = (null, null, null, false, false, false);
        After(ref _lookEnds, IsHost ? WaitFor : LookFor, () =>
        {
            Nobody = true;
            Update();
        });
    }

    /// <summary>Called before the new state is taken over.</summary>
    private void Notice(LobbyState state, LobbyInfo? friend, int? seconds)
    {
        if (friend != null) (_wasHere, _left) = (true, false);
        else if (Friend != null) _left = state != LobbyState.NoAnswer;
        if (state == LobbyState.Off || seconds != null || (friend != null && Friend == null)) Happened = null;
        // Without a connection it is not the friend who left.
        else if (friend == null && Friend != null && state != LobbyState.NoAnswer) Say(L.F("{0} left the lobby. Your code still works.", FriendStart));
        else if (Seconds is { } left && friend != null && !_iStopped && !_starting && Model.GameRun == GameRun.Closed)
            Say(left == 0 ? L.T("The start did not work. Try it again.") : L.F("{0} stopped the countdown.", FriendStart));
        else if (Ready && Friend is { Ready: true } && friend is { Ready: false, Game: GameRun.Closed }) Say(L.F("{0} pressed Not yet.", FriendStart));
        if (seconds == null) _iStopped = false;
    }

    /// <summary>One of us changed a compared setting, which takes "ready" back on both PCs.</summary>
    private void NoticeChange(bool mine)
    {
        var text = (mine, Ready, Friend!.Ready) switch
        {
            (true, true, true) => L.T("You both have to press ready again after a change."),
            (true, false, true) => L.F("{0} has to press ready again after a change.", FriendStart),
            (true, true, false) => L.T("Press ready again after a change."),
            (false, true, _) => L.F("{0} changed a setting. Press ready again.", FriendStart),
            _ => null,
        };
        if (text != null) Say(text);
    }

    private void Say(string text)
    {
        Happened = new(NoteKind.None, text);
        NewsSeen();
    }

    /// <summary>From now on what happened can be read.</summary>
    private void NewsSeen()
    {
        if (Happened == null) return;
        After(ref _newsEnds, NewsStay, () =>
        {
            if (_page != null) return;  // Show starts the time again
            Happened = null;
            Update();
        });
    }

    private static void After(ref DispatcherTimer? timer, TimeSpan wait, Action then)
    {
        timer?.Stop();
        var t = timer = new() { Interval = wait };
        t.Tick += (_, _) =>
        {
            t.Stop();
            then();
        };
        t.Start();
    }
}
