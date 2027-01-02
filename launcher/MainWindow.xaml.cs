// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media.Animation;
using Cdmp.Launcher.Screens;

namespace Cdmp.Launcher;

internal sealed partial class MainWindow : Window
{
    /// <summary>
    /// The control of every screen. Each is made once and kept, so what was typed is still there after a look at the settings.
    /// Two screens may share one control: then nothing fades and it follows Shell.Screen by itself.
    /// </summary>
    private static readonly Dictionary<Screen, Type> Controls = new()
    {
        [Screen.Home] = typeof(Home), [Screen.HomeFirst] = typeof(HomeFirst), [Screen.HomeFriend] = typeof(Home),
        [Screen.GameMissing] = typeof(GameMissing), [Screen.NoLine] = typeof(NoLink), [Screen.NoLink] = typeof(NoLink),
        [Screen.Join] = typeof(Join), [Screen.Host] = typeof(Host), [Screen.HostFirst] = typeof(Host), [Screen.Here] = typeof(Here),
        [Screen.HereWait] = typeof(Here), [Screen.HereFriend] = typeof(Here), [Screen.Problem] = typeof(Problem),
        [Screen.Ready] = typeof(Ready), [Screen.Countdown] = typeof(Countdown), [Screen.Playing] = typeof(Playing), [Screen.PlayingAlone] = typeof(PlayingAlone),
        [Screen.Coop] = typeof(Coop), [Screen.ThisPC] = typeof(ThisPC), [Screen.Licences] = typeof(LicencesPage),
    };

    private readonly Shell _shell;
    private readonly Dictionary<Type, UserControl> _made = [];
    private UserControl? _shown;
    private Dialog? _dialog;
    private IInputElement? _focusBefore;
    private bool _gameWasOpen;

    // The second click of a double click would press what the first one brought to that place.
    static MainWindow() => EventManager.RegisterClassHandler(typeof(ButtonBase), PreviewMouseLeftButtonDownEvent, new MouseButtonEventHandler((_, e) => e.Handled |= e.ClickCount > 1));

    public MainWindow(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        Unofficial.Text = L.T("Unofficial. Not affiliated with Pearl Abyss.");
        ModVersion.Text = L.F("Mod {0}", Model.ModVersion);
        (CoopTab.Content, PCTab.Content) = (L.T("Co-op settings"), L.T("This PC and help"));
        AutomationProperties.SetName(MinimiseButton, L.T("Minimise"));
        AutomationProperties.SetName(CloseButton, L.T("Close"));
        shell.PropertyChanged += (_, _) => Update();
        // The same for Enter held down.
        Pages.PreviewKeyDown += (_, e) => e.Handled = e.IsRepeat && e.Key is Key.Enter or Key.Space && Keyboard.FocusedElement is Button;
        SourceInitialized += (_, _) => Fit(first: true);
        DpiChanged += (_, _) => Fit();
        StateChanged += (_, _) => Update();
        // Steam may have updated the game, or the player closed it or changed its folder.
        Activated += (_, _) => { if (shell.Model.Looked) _ = shell.Model.RefreshAsync(); };
        // A name that is being typed is saved when its field is left.
        Closing += (_, _) => Keyboard.ClearFocus();
        Update();
    }

    private void Update()
    {
        bool gameIsOpen = _shell.Model.GameRun != GameRun.Closed, back = _gameWasOpen && !gameIsOpen;
        _gameWasOpen = gameIsOpen;
        if (back)
        {
            // From the game back to the lobby, also when the window was put away meanwhile.
            WindowState = WindowState.Normal;
            Activate();
        }
        Motion.Still = WindowState == WindowState.Minimized || gameIsOpen;

        bool counting = _shell.Seconds != null;
        PlayTab.Content = _shell.InLobby ? L.T("Lobby") : L.T("Play");
        PlayTab.SetValue(Row.SignProperty, !_shell.InLobby ? "" : _shell.Friend != null ? "lobby-both" : "lobby-alone");
        PlayTab.IsChecked = _shell.Screen is not (Screen.Coop or Screen.ThisPC or Screen.Licences);
        CoopTab.IsChecked = _shell.Screen == Screen.Coop;
        PCTab.IsChecked = _shell.Screen is Screen.ThisPC or Screen.Licences;
        CoopTab.IsEnabled = PCTab.IsEnabled = !counting;

        var m = _shell.Model;
        ConnectionNote.Text = m.ConnectionText;
        ConnectionNote.Kind = !m.Looked ? NoteKind.Wait : m.ConnectionGood ? NoteKind.Good : NoteKind.Bad;
        GameNote.Text = !m.Looked ? L.T("Looking for the game") : m.GameFolder != null ? L.T("Game found") : L.T("Game not found");
        GameNote.Kind = !m.Looked ? NoteKind.Wait : m.GameFolder != null ? NoteKind.Good : NoteKind.Bad;

        if (m.Looked) ShowScreen();
        ShowDialogOf(_shell.Dialog);
    }

    private void ShowScreen()
    {
        var type = Controls[_shell.Screen];
        if (!_made.TryGetValue(type, out var next))
        {
            _made[type] = next = (UserControl)Activator.CreateInstance(type, _shell)!;
            // While it fades away it still has its Escape button: two of them, and Escape would press neither.
            AccessKeyManager.AddAccessKeyPressedHandler(next, (page, e) => { if (page != _shown && e.Scope == null) (e.Scope, e.Handled) = (page, true); });
        }
        if (next == _shown) return;
        var last = _shown;
        _shown = next;
        // Where the eye goes the keyboard goes: the last screen's button is gone.
        bool hadFocus = last?.IsKeyboardFocusWithin == true;
        next.BeginAnimation(OpacityProperty, null);
        if (next.Parent == null) Pages.Children.Add(next);
        if (last != null && Motion.Allowed && IsVisible)
        {
            last.IsHitTestVisible = false;
            var fade = new DoubleAnimation(0, TimeSpan.FromMilliseconds(150));
            fade.Completed += (_, _) => { if (_shown != last) Pages.Children.Remove(last); };
            last.BeginAnimation(OpacityProperty, fade);
            next.BeginAnimation(OpacityProperty, new DoubleAnimation(0, 1, TimeSpan.FromMilliseconds(150)) { FillBehavior = FillBehavior.Stop });
        }
        else Pages.Children.Remove(last);
        next.IsHitTestVisible = true;
        if (hadFocus) Dispatcher.BeginInvoke(() =>
        {
            next.MoveFocus(new(FocusNavigationDirection.First));
            // Not the way out: who presses Enter once more would leave.
            if (Keyboard.FocusedElement is Button way && way.Style == FindResource("WayBack")) way.MoveFocus(new(FocusNavigationDirection.Next));
        }, System.Windows.Threading.DispatcherPriority.Loaded);
    }

    private void ShowDialogOf(Dialog? dialog)
    {
        if (dialog == _dialog) return;
        if (_dialog == null) _focusBefore = Keyboard.FocusedElement;
        _dialog = dialog;
        Over.Child = dialog;
        Over.Visibility = dialog == null ? Visibility.Collapsed : Visibility.Visible;
        // The screen below is neither to be tabbed into nor to answer Enter and Escape.
        Pages.SetValue(KeyboardNavigation.TabNavigationProperty, dialog == null ? KeyboardNavigationMode.Local : KeyboardNavigationMode.None);
        if (dialog == null) _focusBefore?.Focus();
    }

    private void OnTab(object sender, RoutedEventArgs e)
    {
        _shell.Show(sender == CoopTab ? Screen.Coop : sender == PCTab ? Screen.ThisPC : _shell.PlayScreen);
        Update();  // a click on the tab that is open changes nothing, but the button thinks so
    }

    private void OnMinimise(object sender, RoutedEventArgs e) => WindowState = WindowState.Minimized;
    private void OnClose(object sender, RoutedEventArgs e) => Close();

    // ------------------------------------------------------------ a screen with less room than 1120 x 680 (1920 x 1080 at 150%)

    /// <summary>The whole window evenly smaller when it would not fit; nothing is laid out again (Viewbox).</summary>
    private void Fit(bool first = false)
    {
        var info = new MonitorInfo { Size = Marshal.SizeOf<MonitorInfo>() };
        if (!GetMonitorInfo(MonitorFromWindow(new WindowInteropHelper(this).Handle, 2), ref info)) return;
        var dpi = System.Windows.Media.VisualTreeHelper.GetDpi(this);
        double scale = Math.Min(1, Math.Min((info.Work.Right - info.Work.Left) / dpi.DpiScaleX / 1120, (info.Work.Bottom - info.Work.Top) / dpi.DpiScaleY / 680));
        (Width, Height) = (Math.Floor(1120 * scale), Math.Floor(680 * scale));
        // Windows has placed the middle of the full size: where that does not fit, the title bar would be off the screen.
        if (first && scale < 1)
            (Left, Top) = ((info.Work.Left + info.Work.Right) / dpi.DpiScaleX / 2 - Width / 2, (info.Work.Top + info.Work.Bottom) / dpi.DpiScaleY / 2 - Height / 2);
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Edges { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)]
    private struct MonitorInfo { public int Size; public Edges Monitor, Work; public uint Flags; }
    [DllImport("user32.dll")]
    private static extern IntPtr MonitorFromWindow(IntPtr window, uint flags);
    [DllImport("user32.dll", EntryPoint = "GetMonitorInfoW")]
    private static extern bool GetMonitorInfo(IntPtr monitor, ref MonitorInfo info);
}
