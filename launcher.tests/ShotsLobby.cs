// The pictures of Screens/Lobby, under the names of the design's pictures (A-Here.png), then the other moments of an evening. See Shots.cs.
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using Cdmp.Launcher;
using Cdmp.Launcher.Screens;

internal static partial class Shots
{
    private const string OthersCode = "4K7QM2XP9TBD3RNW", MyCode = "7H2KD9QWXA4TM5VE", LongMe = "Maximilian Ravenscroft", LongFriend = "Alexandria Winterbourne";

    /// <summary>On Mika's PC: Rowan hosts.</summary>
    private static void AsGuest(Scene s) => (s.Settings.Name, s.Settings.FriendName, s.Settings.Host, s.Settings.JoinCode, s.Settings.JoinAddress, s.Settings.HostCode) = ("Mika", "Rowan", false, OthersCode, Scene.Address, MyCode);
    private static void NobodyYet(Scene s) => (s.Settings.FriendName, s.Settings.FriendHasCode) = ("", false);
    private static void LongNames(Scene s) => (s.Settings.Name, s.Settings.FriendName) = (LongMe, LongFriend);
    private static void Sharing(Scene s) => s.Settings.ShareStory = true;

    private static LobbyInfo Rowan(Scene s) => s.Mika with { Name = "Rowan" };
    private static LobbyInfo Long(Scene s) => s.Mika with { Name = LongFriend };

    /// <summary>A guest whose code nobody has open.</summary>
    private static void Look(Scene s, LobbyState state, bool longer = false)
    {
        var wait = Shell.LookFor;
        if (longer) Shell.LookFor = TimeSpan.Zero;
        s.Shell.NoticeEntered();
        s.Shell.Hear(state, null, null);
        while (longer && !s.Shell.Nobody) Scene.Wait(Task.Delay(10));
        Shell.LookFor = wait;
    }

    /// <summary>Presses a button of the shown screen by the words on it.</summary>
    private static void Press(Scene s, string words) =>
        Below(s.Window).OfType<ButtonBase>().First(b => b.IsEnabled && (b.Content as string) == words && Shown(b)).RaiseEvent(new(ButtonBase.ClickEvent));

    // Up to the window, which is never shown itself.
    private static bool Shown(DependencyObject? o) => o is null or Window || ((o as UIElement)?.Visibility ?? Visibility.Visible) == Visibility.Visible && Shown(LogicalTreeHelper.GetParent(o));

    private static IEnumerable<DependencyObject> Below(DependencyObject o) =>
        LogicalTreeHelper.GetChildren(o).OfType<DependencyObject>().SelectMany(c => Below(c).Prepend(c));

    private static T Page<T>(Scene s) => Below(s.Window).OfType<T>().Single();

    private static readonly (string Name, Action<Scene> Before, Action<Scene> Then)[] Lobby =
    [
        ("JoinEmpty", s => s.Settings.Host = false, s => s.Shell.Show(Screen.Join)),
        ("Join", s => (s.Settings.Host, s.Settings.JoinCode, s.Settings.JoinAddress, s.Settings.HostCode, s.Settings.FriendName) = (false, OthersCode, Scene.Address, MyCode, ""), s => s.Shell.Show(Screen.Join)),
        ("HostFirst", NobodyYet, s => s.Lobby()),
        ("Host", _ => { }, s => s.Lobby()),
        ("Here", _ => { }, s => s.Lobby(s.Mika with { Ready = true })),
        ("HereFriend", AsGuest, s => s.Lobby(Rowan(s) with { Ready = true })),
        ("HereWait", _ => { }, s => s.Lobby(s.Mika, ready: true)),
        ("Problem", Sharing, s => s.Lobby(s.Mika with { ModId = "older", ModVersion = "0.5.9", ShareStory = false })),
        ("ProblemFriend", AsGuest, s => s.Lobby(Rowan(s) with { ModId = "newer", ModVersion = "0.10.0", ShareStory = true })),
        ("Ready", _ => { }, s => s.Lobby(s.Mika with { Ready = true }, ready: true)),
        ("ReadyFriend", AsGuest, s => s.Lobby(Rowan(s) with { Ready = true }, ready: true)),
        ("Countdown", _ => { }, s => s.Lobby(s.Mika with { Ready = true }, ready: true, seconds: 3)),
        ("Playing", _ => { }, s =>
        {
            s.Lobby(s.Mika with { Ready = true }, ready: true);
            s.GameIsOpen();
            s.Lobby(s.Mika with { Game = GameRun.Starting });
        }),
        ("PlayingAlone", _ => { }, s =>
        {
            s.Lobby();
            Scene.Wait(s.Shell.StartAloneAsync());
        }),

        // the field for the code
        ("JoinTyping", s => s.Settings.Host = false, s => { s.Shell.Show(Screen.Join); Page<Join>(s).Code.Text = "4k7q m2xp-9tbd"; }),
        ("JoinNoAddress", s => (s.Settings.Host, s.Settings.HostCode) = (false, MyCode), s => { s.Shell.Show(Screen.Join); Page<Join>(s).Code.Text = OthersCode; }),
        ("JoinOwnCode", _ => { }, s => { s.Shell.Show(Screen.Join); Page<Join>(s).Code.Text = s.Settings.HostCode!; }),
        ("JoinNoCode", s => s.Settings.Host = false, s => { s.Shell.Show(Screen.Join); Press(s, "Paste"); }),
        ("JoinLooking", AsGuest, s => Look(s, LobbyState.Waiting)),
        ("JoinNobody", AsGuest, s => Look(s, LobbyState.Waiting, longer: true)),
        ("JoinTaken", AsGuest, s => Look(s, LobbyState.CodeInUse)),
        ("JoinHostLeft", AsGuest, s =>
        {
            Look(s, LobbyState.Waiting);
            s.Lobby(Rowan(s));
            s.Lobby();
        }),
        ("JoinLineGone", AsGuest, s =>
        {
            Look(s, LobbyState.Waiting);
            s.Shell.Hear(LobbyState.NoAnswer, null, null);
        }),

        // waiting
        ("HostReady", _ => { }, s => s.Lobby(ready: true)),
        ("HostNewCode", _ => { }, s => { s.Lobby(); Press(s, "New code"); }),
        ("HostCopied", _ => { }, s => { s.Lobby(); Press(s, "Copy invite"); }),
        ("HostFirstNewCode", NobodyYet, s => { s.Lobby(); Press(s, "New code"); }),
        ("HostFirstCopied", NobodyYet, s => { s.Lobby(); Press(s, "Copy invite"); }),
        ("HostLeft", _ => { }, s => { s.Lobby(s.Mika); s.Lobby(); }),
        ("HostLineGone", _ => { }, s => { s.Lobby(); s.Shell.Hear(LobbyState.NoAnswer, null, null); }),
        ("HostBlocked", _ => { }, s =>
        {
            s.Lobby();
            var rules = OwnRelay.FirewallRules;
            OwnRelay.FirewallRules = () => [$"v2.32|Action=Block|Active=TRUE|Dir=In|Protocol=17|Profile=Public|App={OwnRelay.FilePath}|Name=Crimson Together|"];
            Scene.Wait(s.Shell.Model.LookForLineAsync());
            OwnRelay.FirewallRules = rules;
        }),
        ("HostNobody", NobodyYet, s =>
        {
            var wait = Shell.WaitFor;
            Shell.WaitFor = TimeSpan.Zero;
            s.Shell.NoticeEntered();
            s.Lobby();
            while (!s.Shell.Nobody) Scene.Wait(Task.Delay(10));
            Shell.WaitFor = wait;
        }),
        ("HostLineOff", _ => { }, s =>
        {
            s.Lobby();
            s.Lines = [];
            Scene.Wait(s.Shell.Model.LookForLineAsync());
        }),
        ("HostHome", s => { NobodyYet(s); s.Lines = [Scene.HomeNet]; }, s => { s.Shell.Model.SameHome(); s.Lobby(); }),
        ("HostNoGame", s => s.GameThere = false, s => s.Lobby()),
        ("HostCodeInUse", NobodyYet, s => { s.Lobby(); s.Shell.Hear(LobbyState.CodeInUse, null, null); }),

        // together
        ("HereEnemies", _ => { }, s => s.Lobby(s.Mika with { EnemyHpScale = "1" })),
        ("HereEnemiesFriend", s => { AsGuest(s); s.Settings.EnemyHpScale = "1"; }, s => s.Lobby(Rowan(s) with { EnemyHpScale = "1.5" })),
        ("HereVoice", s => s.Settings.Voice = false, s => s.Lobby(s.Mika with { Voice = true })),
        ("HereSlow", _ => { }, s => s.Lobby(s.Mika with { PingMs = 280 })),
        ("HereSlowFriend", s => { AsGuest(s); s.PingMs = 280; }, s => s.Lobby(Rowan(s))),
        ("HereOnlyMyQuests", Sharing, s => s.Lobby(s.Mika with { ShareStory = false })),
        ("HereOnlyTheirQuests", AsGuest, s => s.Lobby(Rowan(s) with { ShareStory = true })),
        ("HereQuestsShared", Sharing, s => s.Lobby(s.Mika)),
        ("HereChanged", _ => { }, s => { s.Lobby(s.Mika, ready: true); s.Lobby(s.Mika with { EnemyHpScale = "2" }); }),
        ("HereTheyPlay", _ => { }, s => s.Lobby(s.Mika with { Game = GameRun.Running })),
        ("HereNotYet", _ => { }, s => { s.Lobby(s.Mika with { Ready = true }, ready: true); s.Lobby(s.Mika); }),
        ("ReadyStopped", _ => { }, s =>
        {
            s.Lobby(s.Mika with { Ready = true }, ready: true, seconds: 4);
            s.Lobby(s.Mika with { Ready = true });
        }),
        ("PlayingLeft", _ => { }, s => { s.Lobby(s.Mika); s.GameIsOpen(); s.Lobby(); }),

        // other reasons why you cannot start
        ("ProblemBuild", _ => { }, s => s.Lobby(s.Mika with { ModId = "another" })),
        ("ProblemBuildFriend", AsGuest, s => s.Lobby(Rowan(s) with { ModId = "another" })),
        ("ProblemTheirGame", _ => { }, s => s.Lobby(s.Mika with { GameBuild = 1 })),
        ("ProblemBoth", _ => { }, s => s.Lobby(s.Mika with { ModId = "older", ModVersion = "0.5.9", GameBuild = 1 })),

        // 24 letters on both sides
        ("LongHost", LongNames, s => s.Lobby()),
        ("LongHere", s => { LongNames(s); Sharing(s); }, s => s.Lobby(Long(s) with { ShareStory = false, EnemyHpScale = "2" })),
        ("LongHereWait", LongNames, s => s.Lobby(Long(s), ready: true)),
        ("LongProblem", LongNames, s => s.Lobby(Long(s) with { ModId = "older", ModVersion = "0.5.9", ShareStory = true })),
        ("LongReady", LongNames, s => s.Lobby(Long(s) with { Ready = true }, ready: true)),
        ("LongReadyFriend", s => { AsGuest(s); LongNames(s); }, s => s.Lobby(Long(s) with { Ready = true }, ready: true)),
        ("LongCountdown", LongNames, s => s.Lobby(Long(s) with { Ready = true }, ready: true, seconds: 5)),
        ("LongPlaying", LongNames, s => { s.Lobby(Long(s)); s.GameIsOpen(); s.Lobby(Long(s) with { Game = GameRun.Running }); }),
    ];
}
