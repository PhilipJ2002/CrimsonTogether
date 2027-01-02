// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;

namespace Cdmp.Launcher.Screens;

internal sealed partial class HomeFirst : UserControl
{
    private readonly Shell _shell;
    private string? _saved;

    public HomeFirst(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        (Welcome.Text, Title.Text) = (L.T("Welcome"), L.T("Play with a friend"));
        (NameLabel.Text, Wrong.Text) = (L.T("Your name"), L.T("Please enter a name."));
        AutomationProperties.SetName(NameField, NameLabel.Text);
        (HostRow.Title, HostRow.Note) = (L.T("Host a game"), L.T("You get an invite to send to your friend."));
        (JoinRow.Title, JoinRow.Note) = (L.T("Join a friend"), L.T("Your friend sends you an invite."));
        NotSure.Text = L.T("Not sure? The one who is less far in the story should host.");
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    private void Update()
    {
        // Only when it was changed on This PC: what is being typed stays.
        if (_saved == _shell.Settings.Name) return;
        NameField.Text = _saved = _shell.Settings.Name;
        Look();
    }

    private void Look()
    {
        var name = NameField.Text.Trim();
        // While the field is being emptied to type another name nothing is wrong yet.
        bool wrong = name == "" && !NameField.IsKeyboardFocused;
        Ui.SetWrong(NameField, wrong);
        Wrong.Visibility = wrong ? Visibility.Visible : Visibility.Hidden;
        Seen.Visibility = wrong ? Visibility.Hidden : Visibility.Visible;
        // The mod knows only plain English letters, so a name can reach the friend as another one.
        var seen = Ini.CleanName(name);
        Seen.Text = name == "" || seen == name ? L.T("Your friend sees it.") : L.F("Your friend sees {0}.", seen);
    }

    private void OnTyped(object sender, TextChangedEventArgs e) => Look();

    private void OnLeft(object sender, KeyboardFocusChangedEventArgs e)
    {
        Look();
        var name = NameField.Text.Trim();
        if (name == "" || name == _saved) return;
        _shell.Settings.Name = _saved = name;
        _shell.Model.Save();
    }

    private void OnKey(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter) NameField.MoveFocus(new(FocusNavigationDirection.Next));
    }

    /// <summary>Both ways need a name. An empty field gets the keyboard and says so.</summary>
    private bool HasName()
    {
        if (NameField.Text.Trim() != "") return true;
        NameField.Focus();
        return false;
    }

    private void OnHost(object sender, RoutedEventArgs e)
    {
        if (HasName()) _shell.OpenLobby();
    }

    private void OnJoin(object sender, RoutedEventArgs e)
    {
        if (HasName()) _shell.Show(Screen.Join);
    }
}
