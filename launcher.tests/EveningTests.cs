// The first evening of two players and the start of the second, clicked through as they would: two real windows, far outside of
// every screen, their real models and lobbies, and the relay that the host's launcher starts. Only the game and the VPN are stand-ins.
using System.Text.Json;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media;
using Cdmp.Launcher;

internal static partial class WindowTests
{
    /// <summary>One player's PC. Closed and opened again, the launcher has what it had saved.</summary>
    private sealed class Pc(string name, string address, Action<bool, string> check)
    {
        private Settings _saved = new() { Name = "PC of " + name };
        public readonly List<string> Started = [];
        public bool Plays;
        public IReadOnlyList<Line> Lines = [new(LineKind.Radmin, System.Net.IPAddress.Parse(address), 8)];
        public Shell Shell = null!;
        public MainWindow Window = null!;

        public Screen Screen => Shell.Screen;
        public string Ini => File.ReadAllText(Path.Combine(Shots.FakeGame(name), "CrimsonTogether.ini"));

        public void Open()
        {
            var model = new Model(_saved) { FindLines = () => Lines, FindGame = () => Shots.FakeGame(name), GameRuns = () => Plays, Run = p => Started.Add(p.FileName), GameCheckEvery = TimeSpan.FromMilliseconds(20) };
            // The VPN leads to Rowan's PC, which is this one. He himself needs no such help.
            if (name != "Rowan") model.RelayAt = $"127.0.0.1:{OwnRelay.Port}";
            Shell = new Shell(model, new DiscordStatus("", ""));
            Window = new MainWindow(Shell) { WindowStartupLocation = WindowStartupLocation.Manual, Left = -20000, Top = -20000, ShowActivated = false, ShowInTaskbar = false };
            Window.Closed += (_, _) => Shell.Dispose();  // the last window of the program: App does the same
            Window.Show();
            _ = Shell.WatchAsync();
        }

        /// <summary>By the button in the title bar.</summary>
        public void Close()
        {
            Click("Close");
            _saved = JsonSerializer.Deserialize<Settings>(JsonSerializer.Serialize(Shell.Settings))!;
        }

        /// <summary>Presses what has these words on it, if the mouse could: seen, usable, and nothing over it.</summary>
        public void Click(string words)
        {
            Settle();
            var root = (FrameworkElement)Window.Content;
            var button = Below(root).OfType<ButtonBase>().FirstOrDefault(b => b is { IsVisible: true, IsEnabled: true }
                && (b is RowButton row ? row.Title : b.Content as string ?? AutomationProperties.GetName(b)) == words
                && root.InputHitTest(b.TranslatePoint(new(b.ActualWidth / 2, b.ActualHeight / 2), root)) is Visual hit && b.IsAncestorOf(hit));
            check(button != null, $"evening: {name} cannot click \"{words}\" on {Screen}");
            button?.Focus();
            button?.RaiseEvent(new(ButtonBase.ClickEvent));
            Settle();
        }

        public async Task Key(Key key, string? on = null)
        {
            // While one screen fades into the next both have an Escape button, and Escape presses neither: 150 ms, nobody is faster.
            var pages = (Panel)Window.FindName("Pages");
            for (int i = 0; i < 500 && pages.Children.Count > 1; i++) await Task.Delay(10);
            check(pages.Children.Count == 1, $"evening: {name}: the last screen is gone from {Screen}");
            if (!Window.IsKeyboardFocusWithin) Window.Focus();  // the player turns to this PC
            if (on != null) Below((Visual)Window.Content).OfType<Control>().First(c => c.IsVisible && c.Name == on).Focus();
            Press(key, (HwndSource)PresentationSource.FromVisual(Window));
        }

        public void Type(string field, string text)
        {
            var box = Below((Visual)Window.Content).OfType<TextBox>().First(t => t.IsVisible && t.Name == field);
            box.Focus();
            box.Text = text;
        }
    }

    private const string RowansAddress = "26.5.17.203";

    internal static async Task EveningAsync(Action<bool, string> check, string? pictures = null)
    {
        async Task<bool> Until(Func<bool> so)
        {
            for (int i = 0; i < 1500 && !so(); i++) await Task.Delay(10);
            return so();
        }
        Pc rowan = new("Rowan", RowansAddress, check), mika = new("Mika", "26.77.1.9", check);
        async Task See(Screen his, Screen hers, string what)
        {
            check(await Until(() => rowan.Screen == his && mika.Screen == hers), $"evening: {what}: {rowan.Screen}, {mika.Screen}");
            Settle();
        }
        int step = 0;
        async Task Look(string what, params Pc[] whose)
        {
            step++;
            if (pictures == null) return;
            if (whose.Any(p => p.Screen != Screen.Countdown)) await Task.Delay(2500);  // the figure has locked, the screens have changed
            foreach (var p in whose) Shots.Draw((FrameworkElement)p.Window.Content, 1, Path.Combine(pictures, $"{step:00}-{what}-{(p == rowan ? "Rowan" : "Mika")}.png"));
        }
        var copied = "";
        (ClipText.Get, ClipText.Set) = (() => copied, text => copied = text);

        // The first evening: names, a network for two, an invite that is sent, quests for both.
        var radmin = rowan.Lines;
        rowan.Lines = [];
        rowan.Open();
        mika.Open();
        await See(Screen.HomeFirst, Screen.HomeFirst, "the first start");
        check(await Until(() => mika.Shell.Model.ConnectionGood) && !rowan.Shell.Model.ConnectionGood, "evening: only Mika has the VPN");
        rowan.Type("NameField", "Rowan");
        mika.Type("NameField", "Mika");
        await Look("first-start", rowan);
        rowan.Click("Host a game");
        await See(Screen.NoLine, Screen.HomeFirst, "Rowan needs a network first");
        await Look("no-network", rowan);
        rowan.Lines = radmin;  // he has installed it meanwhile
        check(await Until(() => rowan.Shell.Dialog != null), "evening: the launcher notices, and says what Windows will ask");
        await Look("firewall", rowan);
        rowan.Click("All right");
        await See(Screen.HostFirst, Screen.HomeFirst, "Rowan hosts");
        check(await Until(() => rowan.Shell.LobbyState == LobbyState.Waiting), $"evening: his launcher has started the relay ({rowan.Shell.LobbyState}, {rowan.Shell.Model.RelayProblem})");
        check(rowan.Shell.Settings.Name == "Rowan", "evening: the name is saved on the way");
        rowan.Click("Copy invite");
        await Look("invite", rowan);
        mika.Click("Join a friend");
        await Look("code-from-the-clipboard", mika);
        await mika.Key(Key.Enter);
        await See(Screen.Here, Screen.HereFriend, "the copied invite leads to the friend");
        check(rowan.Shell is { FriendName: "Mika", Model.FriendHasInvite: true } && mika.Shell is { FriendName: "Rowan", Settings.JoinAddress: RowansAddress }, "evening: they know each other");
        check(await Until(() => mika.Shell.Model.PingMs is { } ms && rowan.Shell.Model.PingMs == ms), "evening: both see the way between them, as Mika's PC measures it");
        await Look("met", rowan, mika);

        rowan.Click("Co-op settings");
        await rowan.Key(Key.Space, on: "ShareStory");
        check(rowan.Shell is { Screen: Screen.Coop, InLobby: true, Settings.ShareStory: true }, "evening: Space turns the switch, the lobby stays open");
        await rowan.Key(Key.Escape);
        await See(Screen.Here, Screen.HereFriend, "Escape leads back to the lobby");
        check(await Until(() => mika.Shell.Friend is { ShareStory: true }), "evening: Mika sees that Rowan shares quests");
        await Look("only-Rowan-shares", rowan, mika);
        mika.Click("Co-op settings");
        await mika.Key(Key.Space, on: "ShareStory");
        await Look("both-share", mika);
        mika.Click("Back to the lobby");
        check(await Until(() => rowan.Shell.Checks.All(c => c.Fine) && mika.Shell.Checks.All(c => c.Fine)), "evening: all six are good");

        // Ready, a countdown that is stopped, and one that is not.
        mika.Click("I am ready");
        rowan.Click("This PC and help");
        check(await Until(() => rowan.Shell.Friend is { Ready: true }) && rowan.Screen == Screen.ThisPC && !rowan.Shell.StartTogether(), "evening: one alone cannot start, and nothing pulls Rowan away from the settings");
        await Look("Mika-waits", rowan, mika);
        rowan.Click("Lobby");
        rowan.Click("I am ready");
        await See(Screen.Ready, Screen.Ready, "both ready");
        await Look("both-ready", rowan, mika);
        rowan.Click("Start together");
        await See(Screen.Countdown, Screen.Countdown, "both count");
        await Look("countdown", rowan, mika);
        await mika.Key(Key.Escape);
        await See(Screen.Ready, Screen.Ready, "a stop leads back to both ready");
        check(rowan.Shell.Happened?.Text == "Mika stopped the countdown." && mika.Shell.Happened == null, "evening: only the other one is told who stopped it");
        check(rowan.Started.Count + mika.Started.Count == 0, "evening: no game starts after a stop");
        await Look("stopped", rowan);
        bool again = false;  // it may take a moment until Rowan's PC knows that both are ready once more
        check(await Until(() => again || (again = rowan.Shell.StartTogether())), "evening: and once more");
        await See(Screen.Playing, Screen.Playing, "both play");
        check(await Until(() => rowan.Started.Count > 0 && mika.Started.Count > 0), "evening: both games start");
        (rowan.Plays, mika.Plays) = (true, true);
        check(await Until(() => rowan.Shell.Friend is { Game: GameRun.Running } && mika.Shell.Friend is { Game: GameRun.Running }), "evening: each sees that the other is in the game");
        check(rowan.Started.Count == 1 && mika.Started.Count == 1, $"evening: each game starts once ({rowan.Started.Count}, {mika.Started.Count})");
        check(rowan.Shell.Happened == null && mika.Shell.Happened == null, "evening: a start is no news");
        foreach (var (section, key) in new[] { ("relay", "room"), ("relay", "server"), ("coop", "share_story"), ("coop", "enemy_hp_scale") })
            check(Ini.Get(rowan.Ini, section, key) is { Length: > 0 } same && same == Ini.Get(mika.Ini, section, key), $"evening: both games get the same {key}");
        check(Ini.Get(rowan.Ini, "net", "role") == "host" && Ini.Get(mika.Ini, "net", "role") == "guest" && Ini.Get(mika.Ini, "coop", "share_story") == "1", "evening: Rowan's game hosts, Mika's joins, quests are shared");
        await Look("playing", rowan, mika);

        // The game is closed: the window comes back, and the lobby is still there.
        rowan.Window.WindowState = WindowState.Minimized;
        mika.Click("This PC and help");
        await Look("settings-while-playing", mika);
        await mika.Key(Key.Escape);
        check(mika.Screen == Screen.Playing, "evening: Escape leads back to the running game");
        (rowan.Plays, mika.Plays) = (false, false);
        await See(Screen.Here, Screen.HereFriend, "both games are closed");
        check(rowan.Window.WindowState == WindowState.Normal && rowan.Shell is { Ready: false, LobbyState: LobbyState.Together }, "evening: the window is back, the lobby still open");
        mika.Close();
        check(await Until(() => rowan.Screen == Screen.Host) && rowan.Shell.News?.Text == "Mika left the lobby. Your code still works.", "evening: Rowan is told");
        await Look("Mika-left", rowan);

        // The next evening: one click each.
        mika.Open();
        check(await Until(() => mika.Screen == Screen.HomeFriend), "evening: Mika's launcher knows who hosted");
        await Look("next-evening", mika);
        mika.Click("Join Rowan again");
        await See(Screen.Here, Screen.HereFriend, "met again without an invite");
        rowan.Click("Leave the lobby");
        await See(Screen.Home, Screen.Join, "Rowan leaves");
        await Look("Rowan-left", rowan, mika);
        await mika.Key(Key.Escape);
        check(mika.Shell is { Screen: Screen.HomeFriend, LobbyState: LobbyState.Off }, "evening: Escape leads out of the search");
        mika.Click("Host instead");
        mika.Click("All right");
        check(mika.Shell is { Screen: Screen.HostFirst or Screen.Host, IsHost: true }, "evening: the other way round");
        rowan.Close();  // and his relay with him
        check(await Until(() => mika.Shell.LobbyState is not LobbyState.Waiting) && await Until(() => mika.Shell.LobbyState == LobbyState.Waiting), $"evening: now Mika's launcher has a relay of its own ({mika.Shell.LobbyState})");
        mika.Click("This PC and help");
        mika.Type("PlayerName", "Mika B");
        mika.Close();
        check(mika.Shell.Settings.Name == "Mika B", "evening: a name that was being typed when the window closed is saved");
    }
}
