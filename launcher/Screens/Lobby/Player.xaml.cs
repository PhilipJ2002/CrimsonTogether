// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

/// <summary>What stands under a medallion (HorizontalContentAlignment="Center") or beside the figure (Right, Left).</summary>
internal sealed partial class Player : UserControl
{
    /// <summary>The friend's words; else mine.</summary>
    public bool Friend { get; set; }

    public Player() => InitializeComponent();

    public void Update(Shell s)
    {
        var side = Fits.HorizontalAlignment = HorizontalContentAlignment;
        Role.TextAlignment = side switch { HorizontalAlignment.Right => TextAlignment.Right, HorizontalAlignment.Center => TextAlignment.Center, _ => TextAlignment.Left };
        Who.FontSize = side == HorizontalAlignment.Center ? 24 : 25;
        State.HorizontalContentAlignment = side;

        Who.Text = !Friend ? s.Model.Name : s.FriendName != "" ? s.FriendName : L.T("Your friend");

        bool playing = s.PlayScreen is Screen.Playing or Screen.PlayingAlone, gone = Friend && s.Friend == null, ready = Friend ? s.Friend?.Ready == true : s.Ready, alone = s.Screen is Screen.Host or Screen.HostFirst;
        Role.Text = gone ? playing ? L.T("Not in the lobby") : L.T("Not here yet")
            : !Friend ? s.IsHost ? L.T("You host") : L.T("You join")
            : s.IsHost ? L.T("Joined") : L.T("Hosts");
        // There is room for one line beside the figure, and in the ink while I wait alone: then the state says more.
        Role.Visibility = !gone && (s.Screen is Screen.Countdown or Screen.Playing || (alone && ready)) ? Visibility.Collapsed : Visibility.Visible;

        // While I am back in the lobby the friend may still play.
        var game = Friend ? s.Friend?.Game ?? GameRun.Closed : playing && s.Model.GameRun == GameRun.Closed ? GameRun.Starting : s.Model.GameRun;
        (State.Kind, State.Text) = game switch
        {
            GameRun.Running => (NoteKind.Good, L.T("In the game")),
            GameRun.Starting => (NoteKind.Wait, L.T("Game is starting")),
            _ when ready => (NoteKind.Good, L.T("Ready")),
            _ => (NoteKind.Wait, L.T("Not ready yet")),
        };
        // On Ready the title says it, on Problem nobody can be ready, and who waits alone is asked by the button.
        State.Visibility = gone || s.Screen is Screen.Ready or Screen.Problem || (alone && !ready) ? Visibility.Collapsed : Visibility.Visible;
    }
}
