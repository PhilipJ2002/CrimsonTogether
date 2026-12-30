// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal sealed partial class Playing : UserControl
{
    private readonly Shell _shell;

    public Playing(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    private void Update()
    {
        var s = _shell;
        if (s.Screen != Screen.Playing) return;
        Both.Kind = s.IsHost ? Role.Host : Role.Join;
        MyWords.Update(s);
        YourWords.Update(s);
        Title.Text = s.Model.GameRun == GameRun.Running ? L.T("Your game is running") : L.T("Your game is starting");
    }

    private void OnZip(object sender, RoutedEventArgs e) => _ = MakeZip(_shell);

    /// <summary>Explorer shows the finished zip; only when that fails there is something to say.</summary>
    internal static Task MakeZip(Shell shell) => shell.Tell(L.T("The zip was not made"), shell.Model.MakeDiagnoseZipAsync());
}
