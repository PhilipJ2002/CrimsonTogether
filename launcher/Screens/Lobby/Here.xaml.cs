// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal sealed partial class Here : UserControl
{
    private readonly Shell _shell;
    private LobbyCheck? _quests;

    public Here(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    private void Update()
    {
        var s = _shell;
        if (s.Screen is not (Screen.Here or Screen.HereWait or Screen.HereFriend)) return;
        var title = s.TheyPlay ? L.F("{0} is in the game", s.FriendStart)
            : s.Ready ? L.T("You are ready")
            : s.IsHost ? L.F("{0} is here", s.FriendStart)
            : Names.Short(s.FriendName) is { } name ? L.F("{0}'s lobby", name) : L.T("You are in the lobby");
        var checks = s.Checks.All(c => c.Fine) ? L.T("All checks are good.") : L.T("Nothing stops the start.");
        Frame.Update(title, checks + " " + (s.TheyPlay ? L.T("You see each other once both are in the world.")
            : s.Ready ? L.F("{0} has to press the button too.", s.FriendStart) : L.T("Press the button when you want to play.")));
        Line.Say(s.News, s.TheyPlay ? L.F("Or wait here until {0} is back in the lobby.", s.FriendShort) : s.IsHost ? L.T("When you are both ready, you press Start together.") : L.F("When you are both ready, {0} starts the game.", s.FriendShort));

        var quests = s.Checks.FirstOrDefault(c => c is { Fine: false, Kind: CheckKind.Quests });
        if (quests != _quests) Quests.Content = quests == null ? null : CheckRow.Make(s, quests, gold: false);
        _quests = quests;
    }
}
