// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal sealed partial class LicencesPage : UserControl
{
    public LicencesPage(Shell shell)
    {
        DataContext = shell;
        InitializeComponent();
        Versions.Text = L.F("Mod {0}, launcher {1}", Model.ModVersion, Model.LauncherVersion);
        Which.SelectedIndex = 0;
    }

    private void OnWhich(object sender, SelectionChangedEventArgs e)
    {
        Words.Text = Which.SelectedIndex switch { 0 => Licences.Own, 1 => Licences.Fonts, _ => Licences.Others };
        Words.ScrollToHome();
    }

    private void OnBack(object sender, RoutedEventArgs e) => ((Shell)DataContext).Back();
}
