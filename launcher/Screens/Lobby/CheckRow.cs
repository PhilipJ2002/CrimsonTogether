// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal static class CheckRow
{
    /// <summary>A check that is not as it should be, as a row of 1010: whose PC, what is wrong, and the button that solves it or who does. Gold = the player can do something now.</summary>
    public static Row Make(Shell shell, LobbyCheck check, bool gold)
    {
        var row = new Row
        {
            Gold = gold, Width = 1010, MinHeight = gold ? 92 : 78, Padding = new(26, 10, 46, 10), TitleSize = 23, NoteSize = 16,
            Sign = shell.IsHost == check.Theirs ? "sign-moon" : "sign-sun", Title = check.Title, Note = check.Text,
        };
        Ui.SetGround(row, gold ? "ground-brass-1010x92-48" : "ground-rest-1010x78-49");
        if (shell.ButtonOf(check) is { } press)
        {
            var button = new Button { Content = press.Label };
            if (gold) button.SetResourceReference(FrameworkElement.StyleProperty, "Dark");
            button.Click += (_, _) => press.Press();
            row.Content = button;
        }
        else if (check.Who == Actor.Friend && !gold)
        {
            var wait = new Note { Kind = NoteKind.Wait, Text = L.F("Waiting for {0}", shell.FriendShort) };
            wait.SetResourceReference(FrameworkElement.StyleProperty, "State");
            row.Content = wait;
        }
        return row;
    }
}
