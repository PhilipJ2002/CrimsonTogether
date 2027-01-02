// The settings pages: every change is on the disk at once, "ready" goes when both compare it, and the buttons do what they say.
using System.Windows.Controls;
using System.Windows.Input;
using Cdmp.Launcher;
using Cdmp.Launcher.Screens;

internal static partial class WindowTests
{
    private static void SettingsScreens(Action<bool, string> check)
    {
        var a = Open(then: s => { s.Lobby(s.Mika, ready: true); s.Shell.Show(Screen.Coop); });
        Shots.Setting<CheckBox>(a, "HorseCopy").IsChecked = false;
        check(!Settings.Load().HorseCopy && a.Shell.Ready, "settings: a switch saves at once, and ready stays when only I see it");
        Shots.Setting<CheckBox>(a, "Villagers").IsChecked = false;
        Shots.Setting<CheckBox>(a, "ShowPet").IsChecked = true;
        check(Settings.Load() is { Villagers: false, ShowPet: true } && a.Shell.Ready, "settings: the villagers and pet boxes are saved");
        Shots.Setting<CheckBox>(a, "Mouth").IsChecked = true;
        check(Settings.Load().Mouth && a.Shell.Ready, "settings: the mouth box is saved");
        foreach (var name in new[] { "ShareStory", "Voice" })
        {
            Scene.Wait(a.Shell.ReadyAsync());
            var box = Shots.Setting<CheckBox>(a, name);
            box.IsChecked = !box.IsChecked;
            check(!a.Shell.Ready && (name == "Voice" ? Settings.Load().Voice : Settings.Load().ShareStory) == box.IsChecked, $"settings: {name} is saved and takes ready back");
        }
        check(Shots.Setting<Row>(a, "Quests").Note is "On for you, off for Mika.", "settings: whose switch is on");
        Shots.Setting<ListBox>(a, "Enemies").SelectedIndex = 2;
        Shots.Setting<ComboBox>(a, "VoiceKey").SelectedIndex = 0;
        check(Settings.Load() is { EnemyHpScale: "2" } saved && saved.VoiceKey == CoopSettings.VoiceKeys[0].Vk, "settings: enemies and the key to talk are saved");
        a.Shell.Model.UseToughness("1");
        check(Shots.Setting<ListBox>(a, "Enemies").SelectedIndex == 0, "settings: what the lobby changes is seen here");
        a.Close();

        a = Open(then: s => s.Shell.Show(Screen.ThisPC));
        using (var host = Host(a))
        {
            var box = Shots.Setting<TextBox>(a, "PlayerName");
            void Type(string name) { box.Focus(); box.Text = name; }
            Type("Rowan");
            a.Shell.Model.Save();
            check(box.Text == "Rowan", "settings: news do not touch a name that is being typed");
            Press(Key.Enter, host);
            check(Settings.Load().Name == "Rowan", "settings: Enter saves the name");
            Type(" \u0141ukasz ");
            Shots.Setting<Button>(a, "ModSwitch").Focus();
            check(Settings.Load().Name == "\u0141ukasz" && Shots.Setting<Row>(a, "NameRow").Note is "Your friend sees \"ukasz\".", "settings: leaving the field saves the name, and it says how the friend sees it");
            Type("  ");
            Shots.Setting<Button>(a, "ModSwitch").Focus();
            check(box.Text == "\u0141ukasz" && Settings.Load().Name == "\u0141ukasz", "settings: no empty name");
            Type("Not this");
            Press(Key.Escape, host);
            check(Settings.Load().Name == "\u0141ukasz" && a.Shell.Screen != Screen.ThisPC, "settings: Escape goes back without the new name");
        }
        a.Close();

        // A game folder of its own: Rowan's is in the other pictures.
        var bin = Shots.FakeGame("Buttons");
        a = Open(s => s.Settings.GameDir = bin, s => s.Shell.Show(Screen.ThisPC));
        bool Becomes(ModState state)
        {
            for (int i = 0; i < 100 && a.Shell.Model.ModState != state; i++) Scene.Wait(Task.Delay(50));
            Settle();
            return a.Shell.Model.ModState == state;
        }
        check(Becomes(ModState.Installed), "settings: the mod is in the game");
        Shots.PressSetting(a, "ModSwitch");
        check(Becomes(ModState.Off) && Shots.Setting<Button>(a, "ModSwitch").Content is "Turn it on", "settings: the mod is turned off");
        Shots.PressSetting(a, "ModSwitch");
        check(Becomes(ModState.Installed), "settings: and on again");
        Shots.PressSetting(a, "ModRemove");
        a.Shell.Dialog!.Close(false);
        Settle();
        check(a.Shell.Model.ModState == ModState.Installed, "settings: kept");
        Shots.PressSetting(a, "ModRemove");
        a.Shell.Dialog!.Close(true);
        check(Becomes(ModState.NotInstalled), "settings: removed after the question");
        var page = (ThisPC)Shots.Find<Grid>(a.Window, "Pages").Children[0];
        Scene.Wait(page.UseFolderAsync(Path.GetTempPath()));
        check(a.Shell.Model.GameFolder == bin && Shots.Setting<Row>(a, "FolderRow").Note is Note { Kind: NoteKind.Bad }, "settings: a folder without the game is refused, the old one stays");
        a.Close();
    }
}
