// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal sealed partial class LobbyFrame : UserControl
{
    public LobbyFrame() => InitializeComponent();

    private Shell Shell => (Shell)DataContext;

    public void Update(string title, string line)
    {
        var s = Shell;
        (Title.Text, Title.FontSize, Line.Text) = (title, title.Length >= 23 ? 30 : 36, line);
        (Me.Kind, You.Kind, You.Empty) = (s.IsHost ? Role.Host : Role.Join, s.IsHost ? Role.Join : Role.Host, s.Friend == null);
        if (Six.Items?.SequenceEqual(s.Checks) != true) Six.Items = s.Checks;
        MyWords.Update(s);
        YourWords.Update(s);

        // My game crashed or was closed for a moment, the friend still plays: back to them, without a countdown.
        bool hadFocus = Middle.IsKeyboardFocusWithin, first = s.Screen == Screen.HostFirst, back = s.TheyPlay;
        static Visibility If(bool so) => so ? Visibility.Visible : Visibility.Collapsed;
        Middle.Visibility = If(s.Screen is Screen.Host or Screen.HostFirst or Screen.Here or Screen.HereWait or Screen.HereFriend);
        Go.Visibility = If(back || (!s.Ready && !first));
        Go.Content = back ? L.T("Start my game") : L.T("I am ready");
        SmallGo.Visibility = If(!s.Ready && first);
        Waiting.Visibility = If(s.Ready && !back);
        WaitingFor.Visibility = If(s.Friend != null);
        WaitingFor.Content = L.F("Waiting for {0}", s.FriendShort);
        Go.IsEnabled = SmallGo.IsEnabled = s.CanReady;
        // The button that was pressed is gone, the other one has taken its place.
        if (hadFocus) (Waiting.Visibility == Visibility.Visible ? NotYet : first ? SmallGo : Go).Focus();
    }

    private void OnLeave(object sender, RoutedEventArgs e) => Shell.Leave();
    private void OnReady(object sender, RoutedEventArgs e) => _ = Shell.TheyPlay ? Shell.StartAloneAsync() : Shell.ReadyAsync();
    private void OnNotReady(object sender, RoutedEventArgs e) => Shell.NotReady();
}
