// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal sealed partial class PlayingAlone : UserControl
{
    private readonly Shell _shell;

    public PlayingAlone(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    private void Update()
    {
        if (_shell.Screen != Screen.PlayingAlone) return;
        Frame.Update(_shell.Model.GameRun == GameRun.Running ? L.T("Your game is running") : L.T("Your game is starting"),
            L.F("This starts only your game. {0} starts theirs on their own PC.", _shell.FriendStart));
    }

    private void OnZip(object sender, RoutedEventArgs e) => _ = Playing.MakeZip(_shell);
}
