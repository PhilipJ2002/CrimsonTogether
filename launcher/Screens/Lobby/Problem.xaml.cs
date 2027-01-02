// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal sealed partial class Problem : UserControl
{
    private readonly Shell _shell;
    private LobbyCheck[] _shown = [];

    public Problem(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    private void Update()
    {
        var s = _shell;
        if (s.Screen != Screen.Problem) return;
        var stops = s.Checks.Where(c => c.Blocks).ToArray();
        Frame.Update(stops.Length == 1 ? L.T("One thing before you start") : L.T("Two things before you start"),
            stops.Length > 1 ? L.T("You can start when both have the same mod and the same game version.")
            : stops[0].Kind == CheckKind.Mod ? L.T("You can start when both have the same mod.") : L.T("You can start when both have the same game version."));

        // First what the player can do now, with a button or by asking the friend; there is room for two.
        LobbyCheck[] rows = [.. stops.OrderBy(c => s.ButtonOf(c) != null ? 0 : c.Kind == CheckKind.Mod ? 1 : 2), .. s.Checks.Where(c => c is { Blocks: false, Title: not "" })];
        rows = rows[..Math.Min(2, rows.Length)];
        if (rows.SequenceEqual(_shown)) return;
        _shown = rows;
        Rows.Children.Clear();
        foreach (var c in rows)
        {
            var row = CheckRow.Make(s, c, gold: Rows.Children.Count == 0 && (s.ButtonOf(c) != null || c.Kind == CheckKind.Mod));
            row.Margin = new Thickness(0, Rows.Children.Count == 0 ? 0 : 6, 0, 0);
            Rows.Children.Add(row);
        }
    }
}
