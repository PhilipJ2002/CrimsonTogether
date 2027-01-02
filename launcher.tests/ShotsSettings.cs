// The pictures of Screens/Settings, under the names of the design's pictures (A-Coop.png). See Shots.cs.
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using Cdmp.Launcher;
using Cdmp.Launcher.Screens;

internal static partial class Shots
{
    /// <summary>A game folder of its own, changed: the other pictures share Rowan's.</summary>
    private static Action<Scene> Folder(string player, Action<string> change) => s =>
    {
        change(s.Settings.GameDir = FakeGame(player));
        s.Settings.GameDirChosen = true;
    };

    private static readonly (string Name, Action<Scene> Before, Action<Scene> Then)[] Settings =
    [
        ("Coop", _ => { }, s => { s.Lobby(s.Mika); s.Shell.Show(Screen.Coop); }),
        ("CoopNoLobby", _ => { }, s => s.Shell.Show(Screen.Coop)),
        ("ThisPC", _ => { }, s => { s.Lobby(s.Mika); s.Shell.Show(Screen.ThisPC); }),
        ("ThisPCNoLobby", _ => { }, s => s.Shell.Show(Screen.ThisPC)),
        ("Licences", _ => { }, s => s.Shell.Show(Screen.Licences)),
        ("CoopShared", s => (s.Settings.ShareStory, s.Settings.Villagers, s.Settings.ShowPet, s.Settings.Host, s.Settings.JoinCode) = (true, true, true, false, s.Settings.HostCode), s => { s.Lobby(s.Mika with { ShareStory = true, EnemyHpScale = "1" }); s.Shell.Show(Screen.Coop); }),
        ("CoopPlaying", s => s.Settings.ShareStory = true, s =>
        {
            s.Lobby(s.Mika with { ShareStory = false });
            s.GameIsOpen();
            s.Shell.Show(Screen.Coop);
        }),
        ("CoopLong", _ => { }, s => { s.Lobby(s.Mika with { Name = "Alexandria Winterbournes", EnemyHpScale = "2" }); s.Shell.Show(Screen.Coop); }),
        ("ThisPCOff", Folder("Off", Mod.TurnOff), s => { s.Settings.ShowOnDiscord = false; s.Lobby(); s.Shell.Show(Screen.ThisPC); }),
        ("ThisPCBlocked", s =>
        {
            s.Settings.Name = "\u0141ukasz";
            Folder("Blocked", bin => File.WriteAllText(Path.Combine(bin, "winmm.dll"), "another mod"))(s);
        }, s => s.Shell.Show(Screen.ThisPC)),
        ("ThisPCNoGame", s => s.GameThere = false, s => s.Shell.Show(Screen.ThisPC)),
        ("ThisPCWrongFolder", _ => { }, s =>
        {
            s.Shell.Show(Screen.ThisPC);
            Scene.Wait(((ThisPC)Find<Grid>(s.Window, "Pages").Children[0]).UseFolderAsync(AppContext.BaseDirectory));
        }),
        ("ThisPCLong", s =>
        {
            s.Settings.Name = "Maximilian Ravenscroftes";  // 24 letters, as many as there can be
            Folder("Older", bin => File.WriteAllText(Path.Combine(bin, "CrimsonTogether.asi"), "another build"))(s);
            foreach (var file in new[] { "dinput8.dll", "dxgi.dll", "a gameplay mod with a long name.asi" }) File.WriteAllText(Path.Combine(s.Settings.GameDir!, file), "");
        }, s => { s.Lobby(s.Mika with { Name = "Alexandria Winterbournes" }); s.Shell.Show(Screen.ThisPC); }),
        ("RemoveMod", _ => { }, s => { s.Shell.Show(Screen.ThisPC); PressSetting(s, "ModRemove"); }),
        ("Privacy", _ => { }, s => { s.Shell.Show(Screen.ThisPC); PressSetting(s, "Privacy"); }),
        ("LicenceFonts", _ => { }, s => { s.Shell.Show(Screen.Licences); Setting<ListBox>(s, "Which").SelectedIndex = 1; }),
    ];

    /// <summary>The control with this x:Name on the shown page.</summary>
    internal static T Setting<T>(Scene s, string name) where T : class => Find<T>((UserControl)Find<Grid>(s.Window, "Pages").Children[0], name);
    internal static void PressSetting(Scene s, string name) => Setting<ButtonBase>(s, name).RaiseEvent(new(ButtonBase.ClickEvent));
}
