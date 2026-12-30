// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

/// <summary>The lobby was to open and the connection does not answer. Goes away by itself: the lobby keeps trying.</summary>
internal sealed partial class NoLink : UserControl
{
    private readonly Shell _shell;

    public NoLink(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        (What.Text, Title.Text) = (L.T("The lobby cannot open"), L.T("No connection"));
        (Again.Title, Again.Note) = (L.T("Try again"), L.T("The launcher also keeps trying by itself."));
        (Zip.Title, Zip.Note) = (L.T("Make a diagnose zip"), L.T("When it stays like this. Send it to your friend."));
        (Online.Text, Firewall.Text) = (L.T("Is this PC online?"), L.T("Does a firewall or virus scanner stop the launcher? Allow it there."));
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    private void Update() => You.Kind = _shell.IsHost ? Role.Host : Role.Join;

    private void OnBack(object sender, RoutedEventArgs e) => _shell.Leave();
    private void OnAgain(object sender, RoutedEventArgs e) => _shell.Enter();

    private async void OnZip(object sender, RoutedEventArgs e)
    {
        if (await _shell.Tell(L.T("The zip could not be made"), _shell.Model.MakeDiagnoseZipAsync())) Zip.Note = L.T("The zip is on your Desktop. Send it to your friend.");
    }
}
