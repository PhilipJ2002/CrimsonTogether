// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal sealed partial class Strip : UserControl
{
    public Strip() => InitializeComponent();

    /// <summary>It has something to say, so the page needs the ink panel that goes across.</summary>
    public static bool IsWide(Shell shell) => shell.InLobby || shell.Model.GameRun != GameRun.Closed;

    public void Update(Shell shell)
    {
        Rings.Key = !shell.InLobby ? "" : shell.Friend != null ? "lobby-both" : "lobby-alone";
        Words.Text = shell.Model.GameRun != GameRun.Closed ? L.T("Your game is running. Changes count from the next start.")
            : !shell.InLobby ? ""
            : shell.Friend != null ? L.F("Your lobby stays open. {0} is in it.", shell.FriendStart)
            : L.F("Your lobby stays open. {0} is not here yet.", shell.FriendStart);
        BackButton.Content = shell.InLobby ? L.T("Back to the lobby") : L.T("Back");
        BackButton.MinWidth = shell.InLobby ? 240 : 200;
        Ui.SetGround(BackButton, shell.InLobby ? "ground-go-240x54-51" : "ground-go-200x54-51");
    }

    private void OnBack(object sender, RoutedEventArgs e) => ((Shell)DataContext).Back();
}
