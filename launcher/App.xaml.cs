// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;

namespace Cdmp.Launcher;

internal sealed partial class App : Application
{
    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        // An error nobody thought of closes the launcher: say so once, instead of vanishing without a word.
        bool told = false;
        DispatcherUnhandledException += (_, x) =>
        {
            if (told) return;
            told = true;
            MessageBox.Show($"The launcher has to close because of an error. Take a picture of this for your friend, then open it again.\n\n{x.Exception}", "Crimson Together", MessageBoxButton.OK, MessageBoxImage.Error);
        };
        var shell = new Shell(new Model(), new DiscordStatus());
        Exit += (_, _) => shell.Dispose();
        new MainWindow(shell).Show();
        _ = shell.WatchAsync();
    }
}
