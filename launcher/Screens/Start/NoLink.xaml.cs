// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

/// <summary>
/// The lobby was to open and there is no way to the friend: no network that both are in (NoLine), or the relay on the host's PC does
/// not answer (NoLink). Goes away by itself: the launcher keeps looking.
/// </summary>
internal sealed partial class NoLink : UserControl
{
    private readonly Shell _shell;
    private bool _zipMade;

    public NoLink(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        Unloaded += (_, _) => _zipMade = false;
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    private void Update()
    {
        var s = _shell;
        if (s.Screen is not (Screen.NoLine or Screen.NoLink)) return;
        You.Kind = s.IsHost ? Role.Host : Role.Join;
        var vpn = !s.IsHost && s.Settings.JoinAddress is { } address ? Line.VpnOf(address) : null;
        bool off = s.Screen == Screen.NoLine && (s.IsHost || vpn == "Radmin VPN") && Line.RadminOff();
        First.Visibility = off ? Visibility.Collapsed : Visibility.Visible;  // they have it: nothing to get
        if (s.Screen == Screen.NoLine)
        {
            (What.Text, Title.Text) = (L.T("One thing first"), L.T("Get connected"));
            (First.Title, First.Note) = (L.T("Get Radmin VPN"), L.T("It is free. Its website opens."));
            (Second.Title, Second.Note) = s.IsHost ? (L.T("We are in the same home"), L.T("Both PCs are on the same router."))
                : (L.T("Paste another invite"), L.T("When your friend has sent you a new one."));
            One.Text = off ? L.T("Radmin VPN is switched off on this PC. Open it and switch it on.")
                : s.IsHost || vpn == "Radmin VPN" ? L.T("You both install Radmin VPN and open it.")
                : vpn != null ? L.F("{0} is in {1}. Open it here too, or you both get Radmin VPN.", s.FriendStart, vpn)
                : L.T("This invite is for the same home. Else you both get Radmin VPN.");
            (Two.Text, Three.Text) = (L.T("One of you creates a network in it, the other one joins it."), L.T("The launcher notices by itself and goes on."));
            Third.Visibility = Visibility.Visible;
            return;
        }
        (First.Title, First.Note) = (L.T("Try again"), L.T("The launcher also keeps trying by itself."));
        Third.Visibility = s.IsHost ? Visibility.Collapsed : Visibility.Visible;
        if (s.IsHost)
        {
            (Second.Title, Second.Note) = (L.T("Make a diagnose zip"), _zipMade ? L.T("The zip is on your Desktop. Send it to your friend.") : L.T("When it stays like this. Send it to your friend."));
            (What.Text, Title.Text) = (L.T("The lobby cannot open"), L.T("No connection"));
            One.Text = s.Model.RelayProblem is { Length: > 0 } problem ? problem : L.T("The launcher starts its connection program once more.");
            Two.Text = L.T("Does a virus scanner stop it? Allow Crimson Together there.");
            return;
        }
        (What.Text, Title.Text) = (L.F("{0}'s PC cannot be reached", s.FriendStart), L.T("No answer yet"));
        // The host's address changes with another VPN, PC or router, and the start screen dials the old one again and again.
        (Second.Title, Second.Note) = (L.T("Paste another invite"), L.T("When your friend has sent you a new one."));
        One.Text = L.F("Is the lobby open? And is this the newest invite from {0}?", s.FriendShort);
        Two.Text = vpn != null ? L.F("Are you both in the same network in {0}?", vpn) : L.T("Are both PCs in the same home network?");
        Three.Text = L.F("Does {0}'s firewall allow Crimson Together, private and public?", s.FriendShort);
    }

    private void OnBack(object sender, RoutedEventArgs e) => _shell.Leave();

    private void OnFirst(object sender, RoutedEventArgs e)
    {
        if (_shell.Screen == Screen.NoLink) _shell.Enter();
        else _ = _shell.Tell(L.T("The page did not open"), Task.FromResult(_shell.Model.Open(Model.VpnUrl)));
    }

    private async void OnSecond(object sender, RoutedEventArgs e)
    {
        if (!_shell.IsHost)
        {
            _shell.Leave(toCode: true);
            return;
        }
        if (_shell.Screen == Screen.NoLine)
        {
            _shell.Model.SameHome();
            return;
        }
        _zipMade = await _shell.Tell(L.T("The zip could not be made"), _shell.Model.MakeDiagnoseZipAsync());
        Update();
    }
}
