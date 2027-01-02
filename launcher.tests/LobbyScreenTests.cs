// The lobby's news, its buttons, and the field for the code: with invented friends, no lobby is open.
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using Cdmp.Launcher;
using Cdmp.Launcher.Screens;

internal static class LobbyScreenTests
{
    public static void Run(Action<bool, string> check)
    {
        News(check);
        Buttons(check);
        CodeField(check);
        NewCode(check);
    }

    private static Scene Open(Action<Scene>? before = null, Action<Scene>? then = null) => Shots.Open(("", before ?? (_ => { }), then ?? (_ => { })));

    private static void News(Action<bool, string> check)
    {
        var a = Open();
        var shell = a.Shell;
        void Says(string? text, string why) => check(shell.News?.Text == text, $"news: {why} ({shell.News?.Text ?? "nothing"})");
        a.Lobby();
        Says(null, "nothing to say");
        a.Lobby(a.Mika);
        a.Lobby();
        Says("Mika left the lobby. Your code still works.", "left");
        a.Lobby(a.Mika);
        Says(null, "and back");
        shell.Hear(LobbyState.NoAnswer, null, null);
        Says("The connection is gone. Trying again.", "without a connection nobody left");

        a.Lobby(a.Mika with { Ready = true }, ready: true, seconds: 3);
        a.Lobby(a.Mika with { Ready = true });
        Says("Mika stopped the countdown.", "stopped");
        a.Lobby(a.Mika with { Ready = true }, seconds: 3);
        shell.StopCountdown();
        a.Lobby(a.Mika with { Ready = true });
        Says(null, "I stopped it myself");
        a.Lobby(a.Mika with { Ready = true }, seconds: 0);
        a.Lobby(a.Mika with { Ready = true });
        Says("The start did not work. Try it again.", "nobody can stop it at 0");

        a.Lobby(a.Mika with { Ready = true });
        check(shell.Screen == Screen.Ready, "news: both ready");
        a.Lobby(a.Mika);
        Says("Mika pressed Not yet.", "not yet");
        a.Lobby(a.Mika with { EnemyHpScale = "2" });
        Says("Mika changed a setting. Press ready again.", "their change");
        a.Lobby(a.Mika with { Ready = true, EnemyHpScale = "2" }, ready: true);
        a.Settings.EnemyHpScale = "2";
        shell.Model.Save();
        Says("You both have to press ready again after a change.", "my change");

        // It stays 8 seconds, but not unseen behind the settings; then comes what is always true.
        (var stay, Shell.NewsStay) = (Shell.NewsStay, TimeSpan.FromMilliseconds(30));
        a.Settings.EnemyHpScale = "1";
        a.Lobby(a.Mika with { Ready = true, EnemyHpScale = "2" }, ready: true);
        shell.Show(Screen.Coop);
        a.Lobby(a.Mika with { EnemyHpScale = "2.5" });
        Scene.Wait(Task.Delay(120));
        check(shell.Happened != null, "news: waits behind the settings");
        shell.Back();
        Scene.Wait(Task.Delay(200));
        check(shell is { Happened: null, News: { Button: "Send mine to Mika" } }, "news: gone after a while, the difference stays");
        Shell.NewsStay = stay;
        a.Close();
    }

    private static void Buttons(Action<bool, string> check)
    {
        var a = Open();
        var shell = a.Shell;
        a.Settings.ShareStory = true;
        a.Lobby(a.Mika with { ShareStory = false, EnemyHpScale = "2", Voice = false });
        void Press(CheckKind kind, string label)
        {
            var button = shell.ButtonOf(shell.Checks[(int)kind]);
            check(button?.Label == label, $"buttons: {kind}: {button?.Label}");
            button?.Press();
        }
        Press(CheckKind.Quests, "Turn mine off");
        check(!a.Settings.ShareStory, "buttons: sharing is off");
        Press(CheckKind.Voice, "Turn mine off");
        check(!a.Settings.Voice, "buttons: voice is off");
        a.Settings.Host = false;
        a.Lobby(a.Mika with { ShareStory = true, EnemyHpScale = "2", Voice = false });
        Press(CheckKind.Enemies, "Take it over");
        check(a.Settings.EnemyHpScale == "2", "buttons: the host's enemies");
        Press(CheckKind.Quests, "Co-op settings");
        check(shell.Screen == Screen.Coop && !a.Settings.ShareStory, "buttons: sharing is never turned on without its page");
        a.Close();

        // The friend still plays: back to them without a countdown.
        a = Open(then: s => s.Lobby(s.Mika with { Game = GameRun.Running }));
        using var host = WindowTests.Host(a);
        var go = Shots.Find<LobbyFrame>(Page<Here>(a), "Frame").FindName("Go") as Button;
        check(go is { IsVisible: true, Content: "Start my game" }, "buttons: the friend is in the game");
        a.Close();
    }

    private static T Page<T>(Scene s) where T : UserControl => LogicalTreeHelper.GetChildren(Shots.Find<Grid>(s.Window, "Pages")).OfType<T>().Single();

    private static void CodeField(Action<bool, string> check)
    {
        const string other = "4K7QM2XP9TBD3RNW", lines = "4K7Q-M2XP-9TBD-3RNW";
        var a = Open(s => (s.Settings.Host, s.Settings.HostCode, s.Settings.FriendName) = (false, "7H2KD9QWXA4TM5VE", ""));
        var shell = a.Shell;
        var copied = "";
        var (get, set) = (ClipText.Get, ClipText.Set);
        (ClipText.Get, ClipText.Set) = (() => copied, text => copied = text);

        copied = shell.Model.Invite.Replace("7H2K-D9QW-XA4T-M5VE", lines);
        shell.Show(Screen.Join);
        var join = Page<Join>(a);
        var (code, enter, right) = (Shots.Find<TextBox>(join, "Code"), Shots.Find<Button>(join, "Enter"), Shots.Find<Button>(join, "Right"));
        check(code.Text == lines && enter.IsEnabled, $"join: the copied invite is there at once ({code.Text})");

        code.Text = "4k7q m2x";
        check(code.Text == "4K7Q-M2X" && !enter.IsEnabled && Shots.Find<Note>(join, "Says").Text == "7 of 16 signs", $"join: typed ({code.Text})");
        // One letter in the middle, as a key does it: the caret stays behind it.
        code.CaretIndex = 2;
        code.SelectedText = "A";
        check(code.Text == "4KA7-QM2X", $"join: a letter in the middle ({code.Text})");
        code.Text = RoomCode.Format(a.Settings.HostCode!);
        check(!enter.IsEnabled && Shots.Find<Note>(join, "Says") is { Kind: NoteKind.Bad }, "join: not with my own code");
        copied = "see you at eight";
        right.RaiseEvent(new(System.Windows.Controls.Primitives.ButtonBase.ClickEvent));
        check(Shots.Find<Note>(join, "Says").Text == "There is no invite in what you copied." && code.Text != "", "join: nothing to paste");

        using (var host = WindowTests.Host(a))
        {
            code.Focus();
            code.Text = lines;
            // Ctrl+V with a whole invite, over what is there
            copied = $"Play with me: {other} {Scene.Address}, now";
            var paste = new DataObjectPastingEventArgs(new DataObject(DataFormats.UnicodeText, copied), false, DataFormats.UnicodeText);
            code.Text = "4K7Q";
            code.RaiseEvent(paste);
            check(paste.CommandCancelled && code.Text == lines, $"join: Ctrl+V with an invite ({code.Text})");

            check(enter.IsEnabled, "join: and may be used");
            // The same code typed by hand has no address: that of the pasted one counts only for its code.
            code.Text = "7K7QM2XP9TBD3RNW";
            check(!enter.IsEnabled && Shots.Find<Note>(join, "Says").Text.StartsWith("No address in it."), "join: a code alone is not enough");
            code.Text = lines;

            a.Settings.JoinCode = other;
            shell.NoticeEntered();
            shell.Hear(LobbyState.Waiting, null, null);
            check(code.IsReadOnly && !enter.IsEnabled && right.Content is "Stop", "join: looking");
            shell.StopLooking();
            WindowTests.Settle();
            check(shell.Screen == Screen.Join && !code.IsReadOnly && code.Text == lines, "join: stop leads back to the code");
            WindowTests.Press(Key.Escape, host);
            check(shell.Screen == Screen.HomeFirst, $"join: Escape goes back ({shell.Screen})");
        }
        (ClipText.Get, ClipText.Set) = (get, set);
        a.Close();
    }

    private static void NewCode(Action<bool, string> check)
    {
        var a = Open(then: s => s.Lobby());
        var copied = "";
        var set = ClipText.Set;
        ClipText.Set = text => copied = text;
        using var host = WindowTests.Host(a);
        var page = Page<Host>(a);
        void Press(string name)
        {
            var b = Shots.Find<Button>(page, name);
            b.Focus();
            WindowTests.Press(Key.Enter, host);
        }
        var before = a.Settings.HostCode;
        Press("KnownNew");
        check(Shots.Find<Row>(page, "Sure").IsVisible && Keyboard.FocusedElement is Button { Name: "Keep" }, "new code: asks first, and Enter once more changes nothing");
        WindowTests.Press(Key.Escape, host);
        check(!Shots.Find<Row>(page, "Sure").IsVisible && a.Settings.HostCode == before, "new code: Escape keeps it");
        Press("KnownNew");
        Press("Make");
        check(a.Settings.HostCode != before && a.Settings is { FriendHasCode: false } && !Shots.Find<Row>(page, "Sure").IsVisible, "new code: made");
        Press("FreshCopy");
        check(RoomCode.Find(copied) == a.Settings.HostCode, $"invite: copied ({copied})");
        ClipText.Set = set;
        a.Close();
    }
}
