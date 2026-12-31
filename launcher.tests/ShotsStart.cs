// The pictures of Screens/Start and of the questions, under the names of the design's pictures (A-Home.png). See Shots.cs.
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using Cdmp.Launcher;

internal static partial class Shots
{
    /// <summary>Name; what this PC is like before the launcher opens; what happens then.</summary>
    private static readonly (string Name, Action<Scene> Before, Action<Scene> Then)[] Start =
    [
        ("Home", _ => { }, _ => { }),
        ("HomeLongNames", s => (s.Settings.Name, s.Settings.FriendName, s.Settings.FriendHasCode) = ("Maximilian Ravenscroft", "Alexandria Winterbourne", false), _ => { }),
        ("HomeFirst", s => (s.Settings.FriendName, s.Settings.FriendHasCode) = ("", false), _ => { }),
        ("HomeFirstNoName", s => (s.Settings.Name, s.Settings.FriendName) = ("", ""), _ => { }),
        ("HomeFirstOtherName", s => (s.Settings.Name, s.Settings.FriendName) = ("Zoë Müller von Hohenfels", ""), _ => { }),
        ("HomeFriend", AsGuest, _ => { }),
        ("GameMissing", s => s.GameThere = false, _ => { }),
        ("GameMissingStill", s => s.GameThere = false, s =>
        {
            Click(s, "Look");
            Scene.Wait(s.Shell.Model.RefreshAsync());
        }),
        ("NoLine", s => s.Lines = [Scene.HomeNet], s => s.Shell.OpenLobby()),
        ("NoLineFriend", s => { AsGuest(s); s.Lines = [Scene.HomeNet]; }, s => s.Shell.JoinLobby()),
        ("NoLink", _ => { }, s => s.Shell.Hear(LobbyState.NoAnswer, null, null)),
        ("NoLinkFriend", s => { AsGuest(s); s.PingMs = null; }, s =>
        {
            s.Shell.Hear(LobbyState.NoAnswer, null, null);
            Scene.Wait(s.Shell.Model.PingAsync());
        }),
        ("FirewallAsks", s => { NobodyYet(s); s.Settings.ToldFirewall = false; }, s => s.Shell.OpenLobby()),
        // Both are asked in the lobby, on "I am ready".
        ("ModIsOff", _ => { }, s =>
        {
            s.Lobby(s.Mika);
            _ = s.Shell.Ask(Questions.ModIsOff());
        }),
        ("GameIsRunning", _ => { }, s =>
        {
            s.Lobby(s.Mika);
            _ = s.Shell.Ask(Questions.GameIsRunning());
        }),
    ];

    /// <summary>Presses a button of the screen that is shown.</summary>
    internal static void Click(Scene s, string name) => Find<Button>(Page(s), name).RaiseEvent(new(ButtonBase.ClickEvent));
    internal static UserControl Page(Scene s) => (UserControl)Find<Grid>(s.Window, "Pages").Children[0];
}
