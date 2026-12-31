// The picture tool (W/shots.ps1): draws screens with invented data into PNG files, all in one run of the program. No window is
// ever shown, no address is asked and no setting of the player is read. Which screens there are: ShotsStart, ShotsLobby, ShotsSettings.
using System.Diagnostics;
using System.Globalization;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Cdmp.Launcher;

/// <summary>One launcher with an invented player, Rowan, and what can happen to it. A picture is a name and such a story.</summary>
internal sealed class Scene
{
    public readonly Settings Settings = new()
    {
        Name = "Rowan", FriendName = "Mika", FriendHasCode = true, HostCode = RoomCode.Normalize("4K7Q-M2XP-9TBD-3RNW"), SentAddress = Address, ToldFirewall = true, Language = "en",
    };
    public const string Address = "26.5.17.203";
    public static readonly Line Vpn = new(LineKind.Radmin, System.Net.IPAddress.Parse(Address), 8), HomeNet = new(LineKind.Home, System.Net.IPAddress.Parse("192.168.1.20"), 24);
    public bool GameThere = true, GameRuns;
    public IReadOnlyList<Line> Lines = [Vpn, HomeNet];
    public int? PingMs = 41;
    public Shell Shell = null!;
    /// <summary>The window, for a click or a text the state cannot say: Find&lt;TextBox&gt;(window, "Code").</summary>
    public MainWindow Window = null!;

    /// <summary>What Mika's launcher says of itself: the same as this one.</summary>
    public LobbyInfo Mika => Shell.Model.Info(false) with { Name = "Mika", PingMs = 41 };

    /// <summary>In the lobby; friend null = not here yet.</summary>
    public void Lobby(LobbyInfo? friend = null, bool ready = false, int? seconds = null)
    {
        Shell.Hear(friend == null ? LobbyState.Waiting : LobbyState.Together, friend, null);
        if (!Shell.IsHost) Wait(Shell.Model.PingAsync());
        if (ready) Wait(Shell.ReadyAsync());
        if (seconds != null) Shell.Hear(LobbyState.Together, friend, seconds);
    }

    /// <summary>Windows says that the game runs.</summary>
    public void GameIsOpen()
    {
        GameRuns = true;
        Wait(Shell.Model.RefreshAsync());
        while (Shell.Model.GameRun != GameRun.Running) Wait(Task.Delay(10));
    }

    public void Close()
    {
        GameRuns = false;  // so its watcher ends
        Shell.Dispose();
    }

    /// <summary>Keeps the window's thread working until something is done.</summary>
    public static void Wait(Task task)
    {
        var frame = new DispatcherFrame();
        task.ContinueWith(_ => frame.Continue = false);
        Dispatcher.PushFrame(frame);
        task.GetAwaiter().GetResult();
    }
}

internal static partial class Shots
{
    /// <summary>Arguments: folder, scale, names (a,b or nothing = all).</summary>
    public static int Run(string[] args)
    {
        var (folder, scale) = (Directory.CreateDirectory(args[0]).FullName, double.Parse(args[1], CultureInfo.InvariantCulture));
        var names = args.Length > 2 && args[2] != "" ? args[2].Split(',') : [.. All.Select(s => s.Name), "Parts"];
        int bad = 0;
        ModelTests.OnWindowThread(() =>
        {
            Prepare(message =>
            {
                Console.WriteLine($"FAIL {message}");
                bad++;
            });
            foreach (var name in names)
            {
                var watch = Stopwatch.StartNew();
                var file = Path.Combine(folder, name + ".png");
                if (name == "Parts") Save(new Parts(), 1120, 4230, scale, file);
                else if (All.FirstOrDefault(s => s.Name.Equals(name, StringComparison.OrdinalIgnoreCase)) is { Name: not null } shot)
                {
                    var scene = Open(shot);
                    Save((FrameworkElement)scene.Window.Content, 1120, 680, scale, file);
                    scene.Close();
                }
                else
                {
                    Console.WriteLine($"There is no screen \"{name}\". There are: {string.Join(", ", All.Select(s => s.Name))}, Parts");
                    bad++;
                    continue;
                }
                Console.WriteLine($"{file} ({watch.ElapsedMilliseconds} ms)");
            }
            return Task.CompletedTask;
        });
        return bad;
    }

    internal static IEnumerable<(string Name, Action<Scene> Before, Action<Scene> Then)> All => [.. Start, .. Lobby, .. Settings];

    /// <summary>Once, on the thread of the windows: the look of the launcher, without starting it.</summary>
    internal static void Prepare(Action<string> complain)
    {
        (ClipText.Get, ClipText.Set) = (() => "", _ => { });
        _ = new Application { Resources = new() { Source = new("/CrimsonTogether;component/Theme.xaml", UriKind.Relative) }, ShutdownMode = ShutdownMode.OnExplicitShutdown };
        PresentationTraceSources.DataBindingSource.Listeners.Add(new Complain(complain));
        PresentationTraceSources.DataBindingSource.Switch.Level = SourceLevels.Warning;
    }

    /// <summary>The launcher as it is after the story; its window is not shown.</summary>
    internal static Scene Open((string Name, Action<Scene> Before, Action<Scene> Then) shot)
    {
        var scene = new Scene();
        shot.Before(scene);
        var game = FakeGame("Rowan");
        var model = new Model(scene.Settings)
        {
            FindGame = () => scene.GameThere ? game : null, GameRuns = () => scene.GameRuns,
            Run = _ => { }, GameCheckEvery = TimeSpan.FromMilliseconds(20),
            FindLines = () => scene.Lines, Ping = _ => Task.FromResult(scene.PingMs), OwnRelay = null, RelayAt = "no address",
        };
        Scene.Wait(model.RefreshAsync());
        scene.Shell = new Shell(model, new DiscordStatus("", ""));
        scene.Window = new MainWindow(scene.Shell);
        shot.Then(scene);
        return scene;
    }

    private static void Save(FrameworkElement root, double width, double height, double scale, string file)
    {
        VisualTreeHelper.SetRootDpi(root, new DpiScale(scale, scale));
        // Twice: what is bound to a size that only the first round knows is right in the second.
        for (int i = 0; i < 2; i++)
        {
            root.Measure(new(width, height));
            root.Arrange(new(0, 0, width, height));
            root.UpdateLayout();
            Dispatcher.CurrentDispatcher.Invoke(() => { }, DispatcherPriority.ContextIdle);
        }
        Draw(root, scale, file);
    }

    /// <summary>What is there now, as large as it is.</summary>
    internal static void Draw(FrameworkElement root, double scale, string file)
    {
        var picture = new RenderTargetBitmap((int)Math.Ceiling(root.ActualWidth * scale), (int)Math.Ceiling(root.ActualHeight * scale), 96 * scale, 96 * scale, PixelFormats.Pbgra32);
        picture.Render(root);
        var png = new PngBitmapEncoder { Frames = { BitmapFrame.Create(picture) } };
        using var to = File.Create(file);
        png.Save(to);
    }

    /// <summary>A player's bin64 folder with this very program as the game: a real version (see the project file) and the build the mod wants.</summary>
    internal static string FakeGame(string player)
    {
        var bin = Path.Combine(Path.GetDirectoryName(Cdmp.Launcher.Settings.FilePath)!, player, "Crimson Desert", "bin64");
        if (Directory.Exists(bin)) return bin;
        Directory.CreateDirectory(bin);
        var exe = File.ReadAllBytes(Path.ChangeExtension(typeof(Shots).Assembly.Location, ".exe"));
        BitConverter.GetBytes(Game.SupportedPeTimestamp).CopyTo(exe, BitConverter.ToInt32(exe, 0x3C) + 8);
        File.WriteAllBytes(Path.Combine(bin, Game.Exe), exe);
        Mod.Install(bin);
        return bin;
    }

    public static T Find<T>(FrameworkElement root, string name) where T : class => root.FindName(name) as T ?? throw new ArgumentException($"There is no {typeof(T).Name} \"{name}\".");

    /// <summary>A binding that finds nothing is a mistake, not a warning nobody reads.</summary>
    private sealed class Complain(Action<string> say) : TraceListener
    {
        public override void Write(string? message) { }
        public override void WriteLine(string? message) => say($"binding: {message}");
    }
}
