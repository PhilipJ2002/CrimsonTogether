// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Input;
using Microsoft.Win32;

namespace Cdmp.Launcher.Screens;

/// <summary>This PC and help. Every change is saved at once.</summary>
internal sealed partial class ThisPC : UserControl
{
    private readonly Shell _shell;
    private bool _wrongFolder, _zipMade;

    public ThisPC(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        shell.PropertyChanged += (_, _) => Update();
        Unloaded += (_, _) => _wrongFolder = _zipMade = false;
        Update();
    }

    private void Update()
    {
        var (m, s) = (_shell.Model, _shell.Settings);
        Ink.Key = Strip.IsWide(_shell) ? "ink-ThisPC" : "ink-ThisPCNoLobby";
        Bottom.Update(_shell);

        if (!PlayerName.IsKeyboardFocused) PlayerName.Text = s.Name;  // not while the player types in it
        Say(NameRow, m.Name == s.Name.Trim() ? null : L.F("Your friend sees \"{0}\".", m.Name));

        if (_wrongFolder) Say(FolderRow, m.GameFolder == null ? L.T("The game is not in that folder.") : L.T("The game is not in that folder. The one before stays."), NoteKind.Bad);
        else if (m.GameFolder == null) Say(FolderRow, L.T("Game not found. Choose its folder."), NoteKind.Bad);
        else Say(FolderRow, s.GameDirChosen ? L.T("Chosen by you") : L.T("Found automatically"));
        FolderRow.ToolTip = m.GameFolder;

        var (title, note) = m.ModState switch
        {
            ModState.Off => (L.F("Mod {0}", Model.ModVersion), L.T("The mod is off. You play alone.")),
            ModState.Different => (L.T("Mod"), L.T("Another one is in the game. Start replaces it.")),
            ModState.ForeignLoader => (L.F("Mod {0}", Model.ModVersion), L.T("Cannot go into the game: another mod is in its place.")),
            ModState.Installed => (L.F("Mod {0}", Model.ModVersion), L.T("Goes into the game at Start.\nTurn it off to play alone without it.")),
            _ => (L.F("Mod {0}", Model.ModVersion), L.T("Goes into the game at Start.")),
        };
        ModRow.Title = title;
        Say(ModRow, note, m.ModState == ModState.ForeignLoader ? NoteKind.Bad : NoteKind.None);
        ModSwitch.Content = m.ModState == ModState.Off ? L.T("Turn it on") : L.T("Turn off");
        bool isIn = m.ModState is ModState.Installed or ModState.Different;
        ModSwitch.Visibility = isIn || m.ModState == ModState.Off ? Visibility.Visible : Visibility.Collapsed;
        ModRemove.Visibility = isIn ? Visibility.Visible : Visibility.Collapsed;
        ModSwitch.IsEnabled = ModRemove.IsEnabled = m.GameRun == GameRun.Closed;  // Windows keeps its files locked

        Say(OthersRow, m.ModState == ModState.ForeignLoader ? L.F("Found: {0} of another mod. It blocks this one.", Path.GetFileName(m.OtherModFile)!)
            : m.OtherModsText == "" ? null : m.OtherModsText);
        NoOthers.Visibility = OthersRow.Note == null ? Visibility.Visible : Visibility.Collapsed;
        ShowOther.Visibility = m.OtherModFile != null ? Visibility.Visible : Visibility.Collapsed;

        Zip.Note = _zipMade ? L.T("It is on your Desktop. Send it to your friend.") : L.T("When something goes wrong: a file for your friend.");
    }

    /// <summary>The line under a row's title. The same again changes nothing, so a screen reader does not say it again.</summary>
    private void Say(Row row, string? text, NoteKind kind = NoteKind.None)
    {
        if (kind == NoteKind.None) row.Note = text;
        else if ((row.Note as Note)?.Text != text)
            row.Note = new Note { Style = (Style)FindResource("State"), FontSize = 15, HorizontalContentAlignment = HorizontalAlignment.Left, Kind = kind, Text = text! };
    }

    private void OnName(object sender, RoutedEventArgs e)
    {
        // Left empty: the old name comes back.
        if (PlayerName.Text.Trim() is { Length: > 0 } name && name != _shell.Settings.Name)
        {
            _shell.Settings.Name = name;
            _shell.Model.Save();
        }
        Update();
    }

    private void OnNameKey(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter) OnName(sender, e);
        else if (e.Key == Key.Escape) PlayerName.Text = _shell.Settings.Name;  // and the page closes: nothing typed is kept
    }

    private async void OnFolder(object sender, RoutedEventArgs e)
    {
        var pick = new OpenFolderDialog { Title = L.T("Pick the folder where Crimson Desert is installed."), InitialDirectory = _shell.Model.GameFolder ?? "" };
        if (pick.ShowDialog(Window.GetWindow(this)) == true) await UseFolderAsync(pick.FolderName);
    }

    /// <summary>What was picked in the folder window.</summary>
    internal async Task UseFolderAsync(string folder)
    {
        _wrongFolder = !(await _shell.Model.SetGameFolderAsync(folder)).Ok;
        Update();
    }

    private void OnModSwitch(object sender, RoutedEventArgs e) =>
        _ = _shell.Model.ModState == ModState.Off
            ? _shell.Tell(L.T("The mod could not be turned on"), _shell.Model.TurnOnAsync())
            : _shell.Tell(L.T("The mod could not be turned off"), _shell.Model.TurnOffAsync());

    private async void OnRemove(object sender, RoutedEventArgs e)
    {
        if (await _shell.Ask(new Dialog
        {
            Title = L.T("Remove the mod from the game?"), Yes = L.T("Remove"), No = L.T("Keep it"),
            Content = L.T("Your settings stay. The next Start puts it back."),
        })) await _shell.Tell(L.T("The mod could not be removed"), _shell.Model.RemoveAsync());
    }

    private void OnShowOther(object sender, RoutedEventArgs e) => Opened(_shell.Model.ShowOtherMod());

    private void OnDiscord(object? sender, DataTransferEventArgs e) => _shell.Model.Save();

    private async void OnZip(object sender, RoutedEventArgs e)
    {
        if (await _shell.Tell(L.T("The zip could not be made"), _shell.Model.MakeDiagnoseZipAsync()))
            _zipMade = true;
        Update();
    }

    private void OnPrivacy(object sender, RoutedEventArgs e) => _ = _shell.Ask(new Dialog
    {
        Title = L.T("What leaves this PC"), Yes = L.T("All right"),
        Content = L.T("The lobby and the game go from your PC to your friend's, through the network you two share. There is no game server.\n\n"
            + "Radmin VPN, or the VPN you chose, carries it, perhaps through its own servers. It sees your two PCs, but not what you send: that is locked with your code.\n\n"
            + "Your friend sees your address in that network, your name, your co-op settings and your character, and your quests while you both share them.\n\n"
            + "Discord learns that you play Crimson Together, unless you turn that off.\n\n"
            + "Nothing else is sent: no logs, no statistics."),
    });

    private void OnBackups(object sender, RoutedEventArgs e) => Opened(_shell.Model.OpenBackups(), L.T("Save backups"));
    private void OnGuide(object sender, RoutedEventArgs e) => Opened(_shell.Model.Open(Model.GuideUrl));
    private void OnLicences(object sender, RoutedEventArgs e) => _shell.Show(Screen.Licences);

    private void Opened(Outcome done, string? failed = null) => _ = _shell.Tell(failed ?? L.T("That could not be opened"), Task.FromResult(done));
}
