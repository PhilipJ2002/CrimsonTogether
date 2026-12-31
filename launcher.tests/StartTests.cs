// The start screens: every row does what it says, the name is asked for, and the questions before "ready" lead on.
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using Cdmp.Launcher;
using Cdmp.Launcher.Screens;

internal static partial class WindowTests
{
    private static void StartScreens(Action<bool, string> check)
    {
        // After a click on a row of the screen with this story
        void Row(string story, string row, Func<Scene, bool> right)
        {
            var s = Shots.Open(Shots.All.First(x => x.Name == story));
            var before = s.Shell.Screen;
            Shots.Click(s, row);
            Settle();
            check(right(s), $"start: {story}, {row}: from {before} to {s.Shell.Screen}, {s.Shell.LobbyState}");
            s.Close();
        }
        Row("Home", "Again", s => s.Shell is { Screen: Screen.Host, IsHost: true, LobbyState: not LobbyState.Off });
        Row("Home", "Instead", s => s.Shell is { Screen: Screen.Join, LobbyState: LobbyState.Off });
        Row("Home", "Coop", s => s.Shell.Screen == Screen.Coop);
        Row("HomeFriend", "Again", s => s.Shell is { Screen: Screen.Join, IsHost: false, LobbyState: not LobbyState.Off });
        Row("HomeFriend", "Instead", s => s.Shell is { Screen: Screen.Host, IsHost: true, LobbyState: not LobbyState.Off });
        Row("HomeFirst", "HostRow", s => s.Shell is { Screen: Screen.HostFirst, IsHost: true, LobbyState: not LobbyState.Off });
        Row("HomeFirst", "JoinRow", s => s.Shell is { Screen: Screen.Join, LobbyState: LobbyState.Off });
        Row("NoLink", "First", s => s.Shell.LobbyState == LobbyState.Connecting);
        Row("NoLine", "Second", s => s.Shell is { Screen: Screen.Host or Screen.HostFirst, LobbyState: not LobbyState.Off });
        Row("NoLine", "Back", s => s.Shell is { Screen: Screen.Home, LobbyState: LobbyState.Off });
        Row("NoLineFriend", "Second", s => s.Shell is { Screen: Screen.Join, LobbyState: LobbyState.Off });
        Row("NoLinkFriend", "Second", s => s.Shell is { Screen: Screen.Join, LobbyState: LobbyState.Off });
        Row("NoLink", "Back", s => s.Shell is { Screen: Screen.Home, LobbyState: LobbyState.Off });

        Network(check);

        // A friend's code that was lost: Join asks for it.
        var a = Open(s => s.Settings.Host = false);
        Shots.Click(a, "Again");
        check(a.Shell is { Screen: Screen.Join, LobbyState: LobbyState.Off }, "start: no code to join with again");
        a.Close();

        a = Open();
        check(Shots.Find<RowButton>(Shots.Page(a), "Again").Note is "You host, as last time. Mika needs no new invite.", "start: the friend has the invite");
        a.Shell.NewCode();
        check(Shots.Find<RowButton>(Shots.Page(a), "Again").Note is "You get an invite to send to your friend.", "start: after a new code the friend does need it");
        a.Close();

        a = Open(s => s.GameThere = false);
        var result = Shots.Find<Note>(Shots.Page(a), "Result");
        Shots.Click(a, "Look");
        Scene.Wait(a.Shell.Model.RefreshAsync());
        Settle();
        check(a.Shell.Screen == Screen.GameMissing && result.Visibility == Visibility.Visible, "start: looked again, still not there, and it says so");
        a.GameThere = true;
        Shots.Click(a, "Look");
        Scene.Wait(a.Shell.Model.RefreshAsync());
        Settle();
        check(a.Shell.Screen == Screen.Home, "start: the game is there now");
        a.Close();
    }

    /// <summary>Radmin VPN comes and goes; and the question before Windows' own.</summary>
    private static void Network(Action<bool, string> check)
    {
        foreach (var (story, there, away) in new[] { ("NoLine", Screen.Host, Screen.Host), ("NoLineFriend", Screen.Join, Screen.NoLine) })
        {
            var s = Shots.Open(Shots.All.First(x => x.Name == story));
            Settle();
            check(s.Shell is { Screen: Screen.NoLine, LobbyState: LobbyState.Off }, $"network: {story}: without one nothing is sent");
            s.Lines = [Scene.Vpn, Scene.HomeNet];
            Scene.Wait(s.Shell.Model.LookForLineAsync());
            Settle();
            check(s.Shell.Screen == there && s.Shell.LobbyState != LobbyState.Off, $"network: {story}: goes on by itself when it is there ({s.Shell.Screen})");
            s.Lines = [Scene.HomeNet];
            Scene.Wait(s.Shell.Model.LookForLineAsync());
            Settle();
            check(s.Shell.Screen == away, $"network: {story}: gone again ({s.Shell.Screen})");
            s.Close();
        }
        foreach (bool yes in new[] { false, true })
        {
            var s = Shots.Open(Shots.All.First(x => x.Name == "FirewallAsks"));
            check(s.Shell is { Dialog.Title: "Windows will ask you once", LobbyState: LobbyState.Off }, "firewall: told before the lobby opens");
            s.Shell.Dialog!.Close(yes);
            Settle();
            check((s.Shell.LobbyState != LobbyState.Off) == yes && s.Settings.ToldFirewall == yes, $"firewall: answered {yes}: {s.Shell.LobbyState}");
            s.Close();
        }
    }

    private static void FirstName(Action<bool, string> check)
    {
        var s = Open(s => (s.Settings.FriendName, s.Settings.FriendHasCode) = ("", false));
        using var host = Host(s);
        var page = Shots.Page(s);
        var field = Shots.Find<TextBox>(page, "NameField");
        var seen = Shots.Find<TextBlock>(page, "Seen");
        field.Focus();
        field.Text = "";
        check(!Ui.GetWrong(field), "name: nothing is wrong while another one is being typed");
        Press(Key.Enter, host);
        check(Keyboard.FocusedElement is RowButton { Name: "HostRow" } && Ui.GetWrong(field), "name: an empty field is wrong once it is left");
        Shots.Click(s, "HostRow");
        check(s.Shell is { Screen: Screen.HomeFirst, LobbyState: LobbyState.Off } && field.IsKeyboardFocused && s.Settings.Name == "Rowan", "name: nobody hosts without a name");
        field.Text = "Zoë";
        s.Shell.Model.Save();
        check(field.Text == "Zoë" && !Ui.GetWrong(field) && seen.Text == "Your friend sees Zo.", $"name: what the friend will see ({seen.Text})");
        Press(Key.Enter, host);
        check(s.Settings.Name == "Zoë", "name: saved when the field is left");
        s.Settings.Name = "Rowan";
        s.Shell.Model.Save();
        check(field.Text == "Rowan" && seen.Text == "Your friend sees it.", "name: changed on This PC, changed here");
        Shots.Click(s, "HostRow");
        check(s.Shell.Screen == Screen.HostFirst, "name: hosts");
        s.Close();
    }

    /// <summary>The questions as they come in the evening: on "I am ready", from what the model finds.</summary>
    private static void AskedWhenReady(Action<bool, string> check)
    {
        var s = Open(then: s => s.Lobby(s.Mika));
        var (shell, model) = (s.Shell, s.Shell.Model);
        using var host = Host(s);
        Scene.Wait(model.TurnOffAsync());
        foreach (var (key, on) in new[] { (Key.Escape, false), (Key.Enter, true) })
        {
            var ready = shell.ReadyAsync();
            Settle();
            check(shell.Dialog is { Title: "The mod is off. Turn it on?" }, "ready: asks when the mod is off");
            Press(key, host);
            Scene.Wait(ready);
            check(shell.Ready == on && model.ModState == (on ? ModState.Installed : ModState.Off), $"ready: the mod is off, {key}: {shell.Ready}, {model.ModState}");
        }
        s.GameIsOpen();
        _ = shell.ReadyAsync();
        Settle();
        check(shell is { Dialog.Title: "Crimson Desert is already running", Ready: false }, "ready: not while the game runs");
        s.Close();
    }

    /// <summary>The second click of a double click would press whatever the first one brought to this place: "I am ready" lies where "Open the lobby" was.</summary>
    private static void DoubleClick(Action<bool, string> check)
    {
        foreach (int count in new[] { 1, 2 })
        {
            var click = new MouseButtonEventArgs(Mouse.PrimaryDevice, 0, MouseButton.Left) { RoutedEvent = Mouse.PreviewMouseDownEvent };
            typeof(MouseButtonEventArgs).GetProperty(nameof(click.ClickCount))!.SetValue(click, count);
            new Button().RaiseEvent(click);
            check(click.Handled == (count == 2), $"window: click {count} of a double click");
        }
    }
}
