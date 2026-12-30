// Shell (which screen, what "ready" means, two launchers that start together) and the window around the screens: the keyboard reaches
// everything and everything has a name. No window is shown: the screens stand in one that Windows keeps for messages only.
using System.Windows;
using System.Windows.Automation.Peers;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Threading;
using Cdmp.Launcher;

internal static partial class WindowTests
{
    public static async Task RunAsync(Action<bool, string> check)
    {
        Shots.Prepare(message => check(false, message));
        Screens(check);
        ReadyTakenBack(check);
        QuestionsAnswered(check);
        StartScreens(check);
        FirstName(check);
        AskedWhenReady(check);
        DoubleClick(check);
        TitleBar(check);
        SettingsScreens(check);
        LobbyScreenTests.Run(check);
        foreach (var shot in Shots.All) Keyboard_(shot, check);
        await TogetherAsync(check);
    }

    private static Scene Open(Action<Scene>? before = null, Action<Scene>? then = null) => Shots.Open(("", before ?? (_ => { }), then ?? (_ => { })));

    // ------------------------------------------------------------ which screen

    private static void Screens(Action<bool, string> check)
    {
        foreach (var (name, _, _) in Shots.All)
        {
            // The pictures' names are the screens' names, but for the second look some have.
            var want = name.Replace("NoLobby", "") switch { "JoinEmpty" => "Join", "ProblemFriend" => "Problem", "ReadyFriend" => "Ready", "ModIsOff" or "GameIsRunning" => "Here", var same => same };
            if (!Enum.TryParse<Screen>(want, out var screen)) continue;  // a group's own picture
            var s = Shots.Open(Shots.All.First(x => x.Name == name));
            check(s.Shell.Screen == screen, $"screen: {name} is shown as {s.Shell.Screen}");
            s.Close();
        }

        var a = Open();
        var shell = a.Shell;
        shell.Hear(LobbyState.NoAnswer, null, null);
        check(shell is { Screen: Screen.NoLink, InLobby: false }, "screen: no answer at first is no lobby");
        a.Lobby();
        shell.Hear(LobbyState.NoAnswer, null, null);
        check(shell is { Screen: Screen.Host, InLobby: true }, "screen: a line that breaks later keeps the lobby on the screen");
        a.Lobby(a.Mika);
        shell.Show(Screen.Licences);
        shell.Hear(LobbyState.Together, a.Mika with { Ready = true }, null);
        check(shell is { Screen: Screen.Licences, PlayScreen: Screen.Here }, "screen: news in the lobby do not close the settings");
        shell.Back();
        check(shell.Screen == Screen.ThisPC, "screen: back from the licences");
        shell.Back();
        check(shell.Screen == Screen.Here, "screen: back to the lobby");
        shell.Show(Screen.Coop);
        a.Lobby(a.Mika, ready: true, seconds: 5);
        shell.Show(Screen.ThisPC);
        check(shell.Screen == Screen.Countdown, "screen: everybody sees the countdown, and nothing covers it");
        shell.Leave();
        check(shell is { Screen: Screen.Home, InLobby: false, Ready: false }, "screen: left");
        check(shell is { FriendShort: "Mika", FriendStart: "Mika" }, "names: a short one in sentences");
        shell.Hear(LobbyState.Together, a.Mika with { Name = "Maximilian Ravenscroft" }, null);
        check(shell is { FriendShort: "your friend", FriendStart: "Your friend", FriendName: "Maximilian Ravenscroft" }, "names: a long one not in sentences");
        a.Close();
        check(new Settings().ShowOnDiscord, "discord: on at first");
    }

    private static void ReadyTakenBack(Action<bool, string> check)
    {
        var a = Open(then: s => s.Lobby(s.Mika, ready: true));
        check(a.Shell is { Ready: true, Screen: Screen.HereWait }, "ready: pressed");
        a.Shell.Hear(LobbyState.Together, a.Mika with { Ready = true }, null);
        check(a.Shell is { Ready: true, Screen: Screen.Ready }, "ready: the friend's own ready changes nothing");
        a.Shell.Hear(LobbyState.Together, a.Mika with { Ready = true, Voice = false }, null);
        check(!a.Shell.Ready, "ready: gone when the friend changes a setting");
        Scene.Wait(a.Shell.ReadyAsync());
        a.Shell.Model.UseToughness("2");
        check(!a.Shell.Ready, "ready: gone when I change one");
        Scene.Wait(a.Shell.ReadyAsync());
        a.Shell.Hear(LobbyState.Together, a.Mika with { ModId = "another build" }, null);
        check(a.Shell is { Ready: false, CanReady: false, Screen: Screen.Problem }, "ready: not with two different mods");
        a.Close();
    }

    private static void QuestionsAnswered(Action<bool, string> check)
    {
        var a = Open();
        var first = a.Shell.Ask(Questions.ModIsOff());
        var second = a.Shell.Ask(Questions.GameIsRunning());
        Settle();
        check(first is { IsCompleted: true, Result: false } && a.Shell.Dialog != null, "question: a second one answers the first with no");
        a.Shell.Show(Screen.Coop);
        Settle();
        check(second is { IsCompleted: true, Result: false } && a.Shell.Dialog == null, "question: gone with its screen");

        using var host = Host(a);
        foreach (var (key, yes) in new[] { (Key.Enter, true), (Key.Escape, false) })
        {
            var asked = a.Shell.Ask(Questions.ModIsOff());
            Settle();
            check(Keyboard.FocusedElement is Button { Name: "Gold" }, "question: the keyboard is on the gold button");
            Press(key, host);
            check(asked.IsCompleted && asked.Result == yes && a.Shell.Dialog == null, $"question: {key}");
        }
        a.Close();
    }

    // ------------------------------------------------------------ the keyboard

    internal static HwndSource Host(Scene s)
    {
        const int messageOnly = -3;
        var host = new HwndSource(new HwndSourceParameters("CrimsonTogether test", 1120, 680) { ParentWindow = messageOnly, WindowStyle = 0 }) { RootVisual = (Visual)s.Window.Content };
        Settle();
        return host;
    }

    internal static void Settle() => Dispatcher.CurrentDispatcher.Invoke(() => { }, DispatcherPriority.ContextIdle);

    internal static void Press(Key key, HwndSource host)
    {
        InputManager.Current.ProcessInput(new KeyEventArgs(Keyboard.PrimaryDevice, host, 0, key) { RoutedEvent = Keyboard.PreviewKeyDownEvent });
        InputManager.Current.ProcessInput(new KeyEventArgs(Keyboard.PrimaryDevice, host, 0, key) { RoutedEvent = Keyboard.PreviewKeyUpEvent });
        Settle();
    }

    private static IEnumerable<DependencyObject> Below(DependencyObject o)
    {
        for (int i = 0; i < VisualTreeHelper.GetChildrenCount(o); i++)
        {
            var child = VisualTreeHelper.GetChild(o, i);
            yield return child;
            foreach (var deeper in Below(child)) yield return deeper;
        }
    }

    /// <summary>Tab comes to every control that can be used, each has a name for a screen reader, and all lies inside the window.</summary>
    private static void Keyboard_((string Name, Action<Scene>, Action<Scene>) shot, Action<bool, string> check)
    {
        var s = Shots.Open(shot);
        using var host = Host(s);
        var root = (FrameworkElement)s.Window.Content;
        // The screen below a question waits; of a choice only the chosen one stands in the row of Tab, the arrow keys do the rest.
        var all = Below(s.Shell.Dialog ?? (DependencyObject)root).OfType<Control>()
            .Where(c => c is { Focusable: true, IsTabStop: true, IsEnabled: true, IsVisible: true } and not ListBox and not ListBoxItem { IsSelected: false }).ToList();
        var reached = new HashSet<IInputElement>();
        if (s.Shell.Dialog == null)
        {
            root.MoveFocus(new(FocusNavigationDirection.First));
            check(Keyboard.FocusedElement is FrameworkElement { Name: "PlayTab" }, $"keyboard: {shot.Name}: Tab begins in the title bar");
        }
        while (Keyboard.FocusedElement is UIElement now && reached.Add(now)) now.MoveFocus(new(FocusNavigationDirection.Next));
        foreach (var c in all)
        {
            var name = c is ContentControl { Content: string text } ? text : UIElementAutomationPeer.CreatePeerForElement(c)?.GetName();
            check(!string.IsNullOrEmpty(name), $"keyboard: {shot.Name}: a {c.GetType().Name} {c.Name} has no name (AutomationProperties.Name)");
            check(reached.Contains(c), $"keyboard: {shot.Name}: Tab does not come to \"{name}\"");
            var at = c.TransformToAncestor(root).TransformBounds(new(c.RenderSize));
            check(new Rect(-1, -1, 1122, 682).Contains(at) || Below(root).OfType<ScrollViewer>().Any(v => v.IsAncestorOf(c)), $"keyboard: {shot.Name}: \"{name}\" is not inside the window ({at})");
        }
        s.Close();
    }

    // ------------------------------------------------------------ the window itself

    [System.Runtime.InteropServices.DllImport("user32.dll", EntryPoint = "SendMessageW")]
    private static extern nint SendMessage(nint window, uint message, nint wide, nint @long);

    /// <summary>A real window, far outside of every screen: Windows drags it by the title bar, but not by what can be clicked there.</summary>
    private static void TitleBar(Action<bool, string> check)
    {
        var s = Open(then: s => s.Lobby(s.Mika));
        var w = s.Window;
        (w.WindowStartupLocation, w.Left, w.Top, w.ShowActivated, w.ShowInTaskbar) = (WindowStartupLocation.Manual, -20000, -20000, false, false);
        w.Show();
        Settle();
        var root = (FrameworkElement)w.Content;
        nint At(double x, double y)
        {
            var p = root.PointToScreen(new(x * root.ActualWidth / 1120, y * root.ActualHeight / 680));
            return SendMessage(new WindowInteropHelper(w).Handle, 0x84 /* WM_NCHITTEST */, 0, (nint)(((int)p.Y & 0xFFFF) << 16 | (int)p.X & 0xFFFF));
        }
        const nint caption = 2, client = 1;
        check(root.ActualWidth == w.Width && Math.Abs(root.ActualWidth / root.ActualHeight - 1120.0 / 680) < .01, $"window: the design fills it ({root.ActualWidth} x {root.ActualHeight} in {w.Width} x {w.Height})");
        check(At(200, 24) == caption && At(850, 10) == caption, "window: the title bar drags it");
        check(At(400, 24) == client && At(550, 24) == client && At(1048, 24) == client && At(1096, 2) == client, $"window: tabs and buttons can be clicked ({At(400, 24)} {At(550, 24)} {At(1048, 24)} {At(1096, 2)})");
        check(At(560, 300) == client && At(2, 300) == client, "window: no edge to pull, its size is fixed");
        w.Close();
        s.Close();
    }

    // ------------------------------------------------------------ two launchers

    private static async Task TogetherAsync(Action<bool, string> check)
    {
        using var relay = new LobbyTests.FakeRelay();
        var code = RoomCode.New();
        (Shell Shell, List<string> Ran) Launcher(string name, bool host)
        {
            var ran = new List<string>();
            var settings = new Settings { Name = name, Relay = relay.Address, Language = "en", HostCode = host ? code : RoomCode.New() };
            var bin = Shots.FakeGame(name);
            var model = new Model(settings) { FindGame = () => bin, GameRuns = () => ran.Count > 0, Run = p => ran.Add(p.FileName), GameCheckEvery = TimeSpan.FromMilliseconds(20) };
            return (new Shell(model, new DiscordStatus("", "")), ran);
        }
        async Task<bool> Until(Func<bool> so)
        {
            for (int i = 0; i < 1000 && !so(); i++) await Task.Delay(10);
            return so();
        }

        var (rowan, rowanRan) = Launcher("Rowan", host: true);
        var (mika, mikaRan) = Launcher("Mika", host: false);
        await rowan.Model.RefreshAsync();
        await mika.Model.RefreshAsync();
        check(!mika.JoinLobby("no code in here") && mika.Screen == Screen.HomeFirst, "together: a text without a code");
        check(mika.JoinLobby(RoomCode.Format(code)) && mika.Screen == Screen.Join, "together: looking for the lobby");
        rowan.OpenLobby();
        check(rowan.Screen == Screen.HostFirst, "together: the first lobby of these two");
        check(await Until(() => rowan.Screen == Screen.Here && mika.Screen == Screen.HereFriend), $"together: met ({rowan.Screen}, {mika.Screen})");
        check(rowan.FriendName == "Mika" && mika.FriendName == "Rowan" && rowan.Settings.FriendHasCode, "together: they know each other");
        await rowan.ReadyAsync();
        check(rowan.Screen == Screen.HereWait && !rowan.StartTogether(), "together: one alone cannot start");
        await mika.ReadyAsync();
        check(await Until(() => rowan.Screen == Screen.Ready && mika.Screen == Screen.Ready), "together: both ready");
        check(rowan.StartTogether() && await Until(() => rowan.Screen == Screen.Countdown && mika.Screen == Screen.Countdown), "together: both count");
        mika.StopCountdown();
        check(await Until(() => rowan.Seconds == null && mika.Seconds == null) && rowanRan.Count + mikaRan.Count == 0, "together: either can stop it");
        check(rowan.Happened?.Text == "Mika stopped the countdown." && mika.Happened == null, "together: only the other one is told who stopped it");
        check(rowan.Screen == Screen.Ready && mika.Screen == Screen.Ready, $"together: a stop leads back to both ready ({rowan.Screen}, {mika.Screen})");
        bool again = false;  // it may take a moment until the host knows that both are ready once more
        check(await Until(() => again || (again = rowan.StartTogether())), "together: and start it again");
        check(await Until(() => rowan.Screen == Screen.Playing && mika.Screen == Screen.Playing), $"together: both play ({rowan.Screen}, {mika.Screen})");
        await Until(() => rowanRan.Count > 0 && mikaRan.Count > 0);  // on a busy PC the mod takes longer to be put in
        await Task.Delay(300);
        check(rowanRan.Count == 1 && mikaRan.Count == 1, $"together: each game starts once ({rowanRan.Count}, {mikaRan.Count})");
        check(rowan.Happened == null && mika.Happened == null, "together: a start is no news");
        rowan.Leave();
        check(await Until(() => mika.Friend == null), "together: the other one sees who left");
        rowanRan.Clear();
        mikaRan.Clear();  // the games are closed
        await Until(() => rowan.Model.GameRun == GameRun.Closed && mika.Model.GameRun == GameRun.Closed);
        rowan.Dispose();
        mika.Dispose();
    }
}
