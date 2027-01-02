// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;
using Microsoft.Win32;

namespace Cdmp.Launcher.Screens;

/// <summary>Goes away by itself as soon as the model knows the game's folder.</summary>
internal sealed partial class GameMissing : UserControl
{
    private readonly Shell _shell;

    public GameMissing(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        (First.Text, Title.Text) = (L.T("One thing first"), L.T("Game not found"));
        (Choose.Title, Choose.Note) = (L.T("Choose the folder"), L.T("Pick the folder where Crimson Desert is installed."));
        (Look.Title, Look.Note) = (L.T("Look again"), L.T("After you have installed the game or moved it."));
        Where.Text = L.T("Where is it? In Steam, right click Crimson Desert, then Manage,\nthen Browse local files.");
    }

    private async void OnChoose(object sender, RoutedEventArgs e)
    {
        var ask = new OpenFolderDialog { Title = Choose.Note as string };
        if (ask.ShowDialog(Window.GetWindow(this)) != true) return;
        await _shell.Model.SetGameFolderAsync(ask.FolderName);
        Say(L.T("The game is not in this folder."));
    }

    private async void OnLook(object sender, RoutedEventArgs e)
    {
        Result.Visibility = Visibility.Collapsed;
        await _shell.Model.RefreshAsync();
        Say(L.T("Still not found. Choose the folder instead."));
    }

    private void Say(string problem)
    {
        Result.Text = problem;
        Result.Visibility = _shell.Model.GameFolder == null ? Visibility.Visible : Visibility.Collapsed;
    }
}
