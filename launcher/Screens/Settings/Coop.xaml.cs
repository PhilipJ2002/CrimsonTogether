// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows.Controls;
using System.Windows.Data;

namespace Cdmp.Launcher.Screens;

/// <summary>Co-op settings. Every change is saved at once; Shell takes "ready" back when both compare it.</summary>
internal sealed partial class Coop : UserControl
{
    private readonly Shell _shell;

    public Coop(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        foreach (var (_, name) in CoopSettings.Toughness) Enemies.Items.Add(L.T(name));
        foreach (var (_, name) in CoopSettings.VoiceKeys) VoiceKey.Items.Add(L.T(name));
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    private void Update()
    {
        var (mine, friend) = (_shell.Settings, _shell.Friend);
        Ink.Key = Strip.IsWide(_shell) ? "ink-Coop" : "ink-CoopNoLobby";
        Bottom.Update(_shell);

        Quests.Note = friend == null ? L.T(mine.ShareStory ? "On. It works when both of you turn it on." : "Off. It works when both of you turn it on.")
            : L.F((mine.ShareStory, friend.ShareStory) switch
            {
                (false, false) => "Off for you, off for {0}.",
                (true, false) => "On for you, off for {0}.",
                (false, true) => "Off for you, on for {0}.",
                _ => "On for you, on for {0}.",
            }, _shell.FriendShort);
        TheirEnemies.Text = friend == null ? L.T("Pick the same as your friend")
            : friend.EnemyHpScale == mine.EnemyHpScale ? L.F("{0} has the same", _shell.FriendStart)
            : L.F("{0} has {1}", _shell.FriendStart, CoopSettings.ToughnessName(friend.EnemyHpScale));
        Enemies.SelectedIndex = Array.FindIndex(CoopSettings.Toughness, t => t.Value == mine.EnemyHpScale);
        VoiceKey.SelectedIndex = Array.FindIndex(CoopSettings.VoiceKeys, k => k.Vk == mine.VoiceKey);

        (Mine.Key, Theirs.Key) = _shell.IsHost ? ("sign-sun", "sign-moon") : ("sign-moon", "sign-sun");
        (MyLine.Good, TheirLine.Good) = (mine.ShareStory, friend?.ShareStory == true);
        Coin.Key = MyLine.Good && TheirLine.Good ? "check-full" : MyLine.Good ? "check-half" : "check-none";
    }

    private void OnSwitch(object? sender, DataTransferEventArgs e) => _shell.Model.Save();

    // Both lists are also set by Update: what is already saved is no choice of the player's.
    private void OnEnemies(object sender, SelectionChangedEventArgs e)
    {
        if (Enemies.SelectedIndex >= 0 && CoopSettings.Toughness[Enemies.SelectedIndex].Value is var value && value != _shell.Settings.EnemyHpScale)
            _shell.Model.UseToughness(value);
    }

    private void OnVoiceKey(object sender, SelectionChangedEventArgs e)
    {
        if (VoiceKey.SelectedIndex < 0 || CoopSettings.VoiceKeys[VoiceKey.SelectedIndex].Vk is var key && key == _shell.Settings.VoiceKey) return;
        _shell.Settings.VoiceKey = key;
        _shell.Model.Save();
    }
}
