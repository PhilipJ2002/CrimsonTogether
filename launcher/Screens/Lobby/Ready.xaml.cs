// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal sealed partial class Ready : UserControl
{
    private readonly Shell _shell;
    private bool _locked;  // since both became ready: a stopped countdown and a look at the settings lead back here without the rings sliding in anew

    public Ready(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        shell.PropertyChanged += (_, _) => Update();
        IsVisibleChanged += (_, _) => Lock();
        Update();
    }

    private void Update()
    {
        var s = _shell;
        if (!s.Ready || s.Friend?.Ready != true) _locked = false;
        if (s.Screen != Screen.Ready) return;
        Both.Kind = s.IsHost ? Role.Host : Role.Join;
        if (Six.Items?.SequenceEqual(s.Checks) != true) Six.Items = s.Checks;
        MyWords.Update(s);
        YourWords.Update(s);
        Start.Visibility = s.IsHost ? Visibility.Visible : Visibility.Collapsed;
        Theirs.Visibility = s.IsHost ? Visibility.Collapsed : Visibility.Visible;
        Theirs.Content = L.F("{0} starts the game", s.FriendStart);
        Line.Say(s.Happened, L.T("A 5 second countdown runs on both screens. Either of you can stop it.\nThen both games start."));
        Lock();
    }

    private void Lock()
    {
        if (_locked || !IsVisible || _shell.Screen != Screen.Ready) return;
        _locked = true;
        Both.Appear();
        Six.Appear();
    }

    private void OnLeave(object sender, RoutedEventArgs e) => _shell.Leave();
    private void OnNotReady(object sender, RoutedEventArgs e) => _shell.NotReady();
    private void OnStart(object sender, RoutedEventArgs e) => _shell.StartTogether();
}
