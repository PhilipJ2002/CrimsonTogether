// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal sealed partial class Host : UserControl
{
    private readonly Shell _shell;
    private bool _asking;

    public Host(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    private void Update()
    {
        var s = _shell;
        if (s.Screen is not (Screen.Host or Screen.HostFirst))
        {
            _asking = false;
            return;
        }
        bool first = s.Screen == Screen.HostFirst;
        InkBelow.Key = first ? "ink-HostFirst" : "ink-Host";
        if (first) Frame.Update(L.T("Invite your friend"), L.T("The empty halves fill in when your friend is here."));
        else Frame.Update(L.F("Waiting for {0}", s.FriendShort), L.F("{0} only has to open the launcher and press Join.", s.FriendStart));

        KnownCode.Text = FreshCode.Text = RoomCode.Format(s.Settings.HostCode!);
        FreshWords.Text = s.Model.Line is { } line ? L.F("Your invite: this code, and the address of this PC in {0}", line.Kind == LineKind.Home ? L.T("your home network") : line.Name) : L.T("Your code");
        static Visibility If(bool so) => so ? Visibility.Visible : Visibility.Collapsed;
        (Known.Visibility, Fresh.Visibility, Sure.Visibility) = (If(!first && !_asking), If(first && !_asking), If(_asking));
        Sure.MinHeight = first ? 92 : 64;
        Canvas.SetTop(Sure, first ? 420 : 428);
        Sure.Title = first ? L.T("The old code stops working.") : L.F("{0}'s old code stops working.", s.FriendStart);

        Steps.Visibility = If(first);
        // The first evening there is one place for both: news before the way out.
        var news = s.News;
        Line.Visibility = If(!first || news != null);
        OldLauncher.Visibility = If(!first || news == null);
        Line.Say(news, L.T("When you are both ready, you press Start together. Both games start after 5 seconds."), "Ivory");
        Canvas.SetTop(Line, first ? 588 : 496);
        Canvas.SetTop(OldLauncher, first ? 594 : 534);
        OldWords.Text = L.F("{0} is in the game already?", s.FriendStart);
    }

    private void Ask(bool so)
    {
        bool hadFocus = IsKeyboardFocusWithin;
        _asking = so;
        Update();
        UpdateLayout();  // before that the row and its buttons are not there
        if (hadFocus) (so ? Keep : _shell.Screen == Screen.HostFirst ? FreshNew : KnownNew).Focus();
    }

    private void OnNewCode(object sender, RoutedEventArgs e) => Ask(true);
    private void OnKeep(object sender, RoutedEventArgs e) => Ask(false);

    private void OnMake(object sender, RoutedEventArgs e)
    {
        _shell.NewCode();
        Ask(false);
    }

    private async void OnCopy(object sender, RoutedEventArgs e)
    {
        var button = (Button)sender;
        if (button.Content is not string words) return;  // it says "Copied" already
        if (!await _shell.Tell(L.T("The invite was not copied"), _shell.Model.Line == null
            ? Task.FromResult(new Outcome(false, L.T("This PC has no network with your friend. Is the VPN on?"))) : ClipText.WriteAsync(_shell.Model.Invite))) return;
        var copied = new StackPanel { Orientation = Orientation.Horizontal };
        var tick = new Sign { Key = "tick", Height = 14, Margin = new(0, 0, 8, 0), VerticalAlignment = VerticalAlignment.Center };
        tick.SetResourceReference(Sign.ColourProperty, "PaleGold");
        copied.Children.Add(tick);
        copied.Children.Add(new ContentPresenter { Content = L.T("Copied") });
        button.Content = copied;
        AutomationProperties.SetName(button, L.T("Copied"));
        await Task.Delay(2000);
        button.Content = words;
        AutomationProperties.SetName(button, words);
    }

    private void OnAlone(object sender, RoutedEventArgs e) => _ = _shell.StartAloneAsync();
}
