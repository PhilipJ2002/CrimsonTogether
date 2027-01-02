// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal sealed partial class Home : UserControl
{
    private readonly Shell _shell;

    public Home(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        PlayWith.Text = L.T("Play with");
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    private void Update()
    {
        var s = _shell.Settings;
        You.Kind = s.Host ? Role.Host : Role.Join;
        Welcome.Text = _shell.YouShort is { } you ? L.F("Welcome back, {0}", you) : L.T("Welcome back");
        if (s.Host)
        {
            // After "New code" or in another network the friend has an old one: then only the first half of the sentence is true.
            (Again.Title, Again.Note) = (L.T("Open the lobby"), _shell.Model.FriendHasInvite ? L.F("You host, as last time. {0} needs no new invite.", _shell.FriendStart) : L.T("You get an invite to send to your friend."));
            (Instead.Title, Instead.Note) = (L.T("Join a friend instead"), L.T("Your friend hosts and sends you an invite."));
        }
        else
        {
            (Again.Title, Again.Note) = (L.F("Join {0} again", _shell.FriendShort), s.JoinAddress != null ? L.T("No invite needed.") : L.T("You need a new invite."));
            (Instead.Title, Instead.Note) = (L.T("Host instead"), L.T("You get an invite to send to your friend."));
        }
        var choices = string.Join(" ", s.EnemyHpScale switch { "1" => L.T("Normal enemies."), "2" => L.T("Much tougher enemies."), _ => L.T("Tougher enemies.") },
            s.ShareStory ? L.T("Quests shared.") : L.T("Quests not shared."), s.Voice ? L.T("Voice chat on.") : L.T("Voice chat off."));
        Coop.Note = choices;
        AutomationProperties.SetName(Coop, $"{L.T("Co-op settings")}. {choices}");
    }

    private void OnAgain(object sender, RoutedEventArgs e)
    {
        if (_shell.IsHost) _shell.OpenLobby();
        else if (!_shell.JoinLobby()) _shell.Show(Screen.Join);
    }

    private void OnInstead(object sender, RoutedEventArgs e)
    {
        if (_shell.IsHost) _shell.Show(Screen.Join);
        else _shell.OpenLobby();
    }

    private void OnCoop(object sender, RoutedEventArgs e) => _shell.Show(Screen.Coop);
}
