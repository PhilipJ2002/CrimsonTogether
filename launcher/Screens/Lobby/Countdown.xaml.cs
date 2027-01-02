// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media.Animation;

namespace Cdmp.Launcher.Screens;

internal sealed partial class Countdown : UserControl
{
    private readonly Shell _shell;
    private int? _seconds;

    public Countdown(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    private void Update()
    {
        var s = _shell;
        if (_seconds == s.Seconds) return;
        _seconds = s.Seconds;
        if (_seconds is not { } n) return;
        Both.Kind = s.IsHost ? Role.Host : Role.Join;
        MyWords.Update(s);
        YourWords.Update(s);
        Line.Text = L.F("Either of you can stop it. {0} sees the same countdown.", s.FriendStart);
        Stop.IsEnabled = n > 0;
        // The lobby says each full second, the ring empties evenly in between. It runs also when Windows wants no movement: it is the clock.
        Both.SecondsLeft = n;
        Both.BeginAnimation(Figure.SecondsLeftProperty, new DoubleAnimation(n, Math.Max(0, n - 1), TimeSpan.FromSeconds(1)));
    }

    private void OnStop(object sender, RoutedEventArgs e) => _shell.StopCountdown();
}
