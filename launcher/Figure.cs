// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
// The lobby's artwork: medallions, the figure of both, the checks. Medallion, Halo and CheckLine stand with their centre (CheckLine: its
// left end) at Canvas.Left and Canvas.Top; Figure and Checks lie at 0, 0 and draw at the design's places in the 1120 x 680 window.
using System.Windows;
using System.Windows.Automation;
using System.Windows.Automation.Peers;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Animation;

namespace Cdmp.Launcher;

/// <summary>Who hosts is the sun, who joins is the moon, on both PCs.</summary>
internal enum Role { Host, Join }

/// <summary>Which half of the first start's pair a medallion is: its rays leave out the side where the other one stands.</summary>
internal enum Faces { Both, Left, Right }

/// <summary>The round sign of a player, or the place of one who is not here yet. Radius 78 (lobby) or 100 (start screens).</summary>
internal sealed class Medallion : Canvas
{
    public static readonly DependencyProperty KindProperty = Property(nameof(Kind), Role.Host), RadiusProperty = Property(nameof(Radius), 78.0),
        FacesProperty = Property(nameof(Faces), Faces.Both), EmptyProperty = Property(nameof(Empty), false);

    public Role Kind { get => (Role)GetValue(KindProperty); set => SetValue(KindProperty, value); }
    public double Radius { get => (double)GetValue(RadiusProperty); set => SetValue(RadiusProperty, value); }
    public Faces Faces { get => (Faces)GetValue(FacesProperty); set => SetValue(FacesProperty, value); }

    /// <summary>Nobody is here: only the turning compass drawing of a medallion.</summary>
    public bool Empty { get => (bool)GetValue(EmptyProperty); set => SetValue(EmptyProperty, value); }

    public Medallion() => IsHitTestVisible = false;

    private static DependencyProperty Property<T>(string name, T initial) =>
        Art.Property<Medallion, T>(name, initial, FrameworkPropertyMetadataOptions.None, m => { if (m.IsInitialized) m.Build(); });

    protected override void OnInitialized(EventArgs e)
    {
        base.OnInitialized(e);
        Build();
    }

    private void Build()
    {
        Children.Clear();
        if (!Empty || Radius == 78) Children.Add(new Halo { Radius = Radius * 1.8 });
        if (!Empty)
        {
            Children.Add(new Layer(Art.Parts($"medallion-{(Kind == Role.Host ? "sun" : "moon")}-{Radius:0}{Faces switch { Faces.Left => "-left", Faces.Right => "-right", _ => "" }}")));
            return;
        }
        var parts = Art.Parts($"empty-{Radius:0}").ToArray();
        var ring = new Layer(parts[..1], keep: false); // a turned picture would be soft
        Motion.SetTurnsIn(ring, 90);
        Children.Add(ring);
        Children.Add(new Layer(parts[1..]));
    }
}

internal enum FigureState { Ready, Countdown, Playing }

/// <summary>
/// Both medallions locked into one figure, with everything behind it: light, rays and the ink that carries the names. Lies at 0, 0 of the
/// window, below the texts. Put a Checks with Around over it on Ready.
/// </summary>
internal sealed class Figure : Canvas
{
    public static readonly DependencyProperty StateProperty = Art.Property<Figure, FigureState>(nameof(State), FigureState.Ready, FrameworkPropertyMetadataOptions.None, f => f.Rebuild()),
        KindProperty = Art.Property<Figure, Role>(nameof(Kind), Role.Host, FrameworkPropertyMetadataOptions.None, f => f.Rebuild()),
        SecondsLeftProperty = Art.Property<Figure, double>(nameof(SecondsLeft), 5, FrameworkPropertyMetadataOptions.None, f => f.ShowSeconds());

    public FigureState State { get => (FigureState)GetValue(StateProperty); set => SetValue(StateProperty, value); }

    /// <summary>What you are: you are always on the left, so where the moon is left the figure is turned over.</summary>
    public Role Kind { get => (Role)GetValue(KindProperty); set => SetValue(KindProperty, value); }

    /// <summary>5 to 0, animate it: the ring empties evenly, the number changes at each full second.</summary>
    public double SecondsLeft { get => (double)GetValue(SecondsLeftProperty); set => SetValue(SecondsLeftProperty, value); }

    private UIElement _left = null!, _right = null!;
    private UIElement[] _late = [];
    private Clock? _clock;
    private TextBlock? _number;

    public Figure()
    {
        IsHitTestVisible = false;
        AutomationProperties.SetName(this, L.T("Both medallions, locked into one figure"));
    }

    protected override AutomationPeer OnCreateAutomationPeer() => new FrameworkElementAutomationPeer(this);

    protected override void OnInitialized(EventArgs e)
    {
        base.OnInitialized(e);
        Build();
    }

    private void Rebuild() { if (IsInitialized) Build(); }

    private void Build()
    {
        var (name, y, r) = State switch
        {
            FigureState.Ready => ("ready", 222, 146.0),
            FigureState.Countdown => ("countdown", 262, 178.0),
            _ => ("playing", 200, 118.0),
        };
        Children.Clear();
        void Add(UIElement e, double left = 560, double? top = null)
        {
            SetLeft(e, left);
            SetTop(e, top ?? y);
            Children.Add(e);
        }

        if (State == FigureState.Ready) Add(new InkPanel { Key = "ink-Ready" }, 0, 0);
        Add(new Halo { Radius = r * 1.8 });
        var light = new Halo { Radius = r * 2.6, Light = true };
        Motion.Loop(light, light, OpacityProperty, new DoubleAnimation(1, .62, TimeSpan.FromSeconds(3.5)) { AutoReverse = true, EasingFunction = new SineEase { EasingMode = EasingMode.EaseInOut } });
        Add(light);
        var rays = new Layer(Art.Parts($"rays-{name}"), keep: false);
        Motion.SetTurnsIn(rays, 240);
        Add(rays);
        Add(new InkPanel { Key = State switch { FigureState.Ready => "ink-Ready-2", FigureState.Countdown => "ink-Countdown", _ => "ink-Playing" } }, 0, 0);

        // The file's groups: big ring, left ring, right ring, lens, arcs that make the rings go over and under each other.
        var parts = Art.Parts($"figure-{name}").Cast<DrawingGroup>().ToArray();
        IEnumerable<Drawing> ring = parts[0].Children;
        if (State == FigureState.Countdown) ring = ring.Where((_, i) => i is 0 or > 4); // 1 to 4: the clock, drawn at run time
        var big = new Layer(ring);
        _left = new Layer(parts[1].Children) { RenderTransform = new TranslateTransform() };
        _right = new Layer(parts[2].Children) { RenderTransform = new TranslateTransform() };
        var lens = new Layer(parts[3..]);
        _late = [big, lens];
        var turned = new Canvas { Children = { big, _left, _right, lens } };
        if (Kind == Role.Join) turned.RenderTransform = new ScaleTransform(-1, 1);
        Add(turned);

        _clock = null;
        _number = null;
        if (State != FigureState.Countdown) return;
        Add(_clock = new Clock(r, ((GeometryDrawing)parts[0].Children[2]).Pen.Brush));
        _number = new TextBlock { Width = 120, Height = 116, FontSize = 104, TextAlignment = TextAlignment.Center, Foreground = Art.Brush(0xFF17110A) };
        _number.SetResourceReference(TextBlock.FontFamilyProperty, "Head");
        AutomationProperties.SetLiveSetting(_number, AutomationLiveSetting.Polite);
        Add(_number, 500, y - 65); // where the digits of Marcellus stand in the middle
        ShowSeconds();
    }

    private void ShowSeconds()
    {
        if (_clock == null) return;
        _clock.Left = Math.Clamp(SecondsLeft / 5, 0, 1);
        _clock.InvalidateVisual();
        var text = Math.Ceiling(SecondsLeft).ToString("0");
        if (_number!.Text == text) return;
        _number.Text = text;
        UIElementAutomationPeer.FromElement(_number)?.RaiseAutomationEvent(AutomationEvents.LiveRegionChanged);
    }

    /// <summary>The two rings slide in and lock. Call it once, when both became ready, together with Checks.Appear.</summary>
    public void Appear()
    {
        if (!Motion.Allowed) return;
        foreach (var (ring, from) in new[] { (_left, -210.0), (_right, 210.0) })
        {
            DoubleAnimationUsingKeyFrames Lock(double first, double last) => new()
            {
                FillBehavior = FillBehavior.Stop,
                KeyFrames = { new DiscreteDoubleKeyFrame(first, KeyTime.FromPercent(0)), new SplineDoubleKeyFrame(last, KeyTime.FromPercent(1), new KeySpline(.2, .7, .2, 1)) },
                Duration = TimeSpan.FromSeconds(1.5),
            };
            ring.RenderTransform.BeginAnimation(TranslateTransform.XProperty, Lock(from, 0));
            ring.BeginAnimation(OpacityProperty, Lock(.2, 1));
        }
        foreach (var late in _late) Motion.FadeIn(late, 1.2, .9);
    }

    /// <summary>The big ring of the countdown: what is left of the five seconds, from 12 o'clock on.</summary>
    private sealed class Clock : FrameworkElement
    {
        private static readonly Brush Dot = Art.Brush(0xFFFFF6E0);
        private readonly double _r;
        private readonly Pen _ground, _ring;
        public double Left = 1;

        public Clock(double r, Brush ring)
        {
            _r = r;
            _ground = new(Art.Brush(0xFF4A402C), r * .042);
            _ring = new(ring, r * .058);
            _ground.Freeze();
            _ring.Freeze();
        }

        protected override void OnRender(DrawingContext dc)
        {
            double a = 2 * Math.PI * Left;
            var end = new Point(_r * Math.Sin(a), -_r * Math.Cos(a));
            dc.DrawEllipse(null, Left < 1 ? _ground : _ring, default, _r, _r);
            if (Left is > 0 and < 1)
            {
                var arc = new PathGeometry([new PathFigure(new(0, -_r), [new ArcSegment(end, new(_r, _r), 0, Left > .5, SweepDirection.Clockwise, true)], false)]);
                dc.DrawGeometry(null, _ring, arc);
            }
            dc.DrawEllipse(Art.Ink, null, end, _r * .05, _r * .05);
            dc.DrawEllipse(Dot, null, end, _r * .034, _r * .034);
        }
    }
}

/// <summary>The line between two checks, Width long: double gold when both ends are good, else dashed.</summary>
internal sealed class CheckLine : FrameworkElement
{
    private static readonly Pen Dashed = MakeDashed();

    public static readonly DependencyProperty GoodProperty = Art.Property<CheckLine, bool>(nameof(Good), false);
    public bool Good { get => (bool)GetValue(GoodProperty); set => SetValue(GoodProperty, value); }

    protected override void OnRender(DrawingContext dc)
    {
        if (Good)
        {
            dc.DrawRectangle(Art.Gold, null, new(0, -2.4, Width, 1.4));
            dc.DrawRectangle(Art.Gold, null, new(0, 1, Width, 1.4));
        }
        else dc.DrawLine(Dashed, default, new(Width, 0));
    }

    private static Pen MakeDashed()
    {
        var p = new Pen(Art.Brush(0xB3C3BCAD), 1.1) { DashCap = PenLineCap.Flat, DashStyle = new([3 / 1.1, 5 / 1.1], 0) };
        p.Freeze();
        return p;
    }
}

/// <summary>The six checks with their lines and words: in one row between the two medallions, or Around the figure on Ready. Lies at 0, 0 of the window, above the medallions.</summary>
internal sealed class Checks : Canvas
{
    private static readonly Brush Warm = Art.Brush(0xFFF0A89C), Pale = Art.Brush(0xFFF0DCB2);

    public static readonly DependencyProperty ItemsProperty = Art.Property<Checks, LobbyCheck[]?>(nameof(Items), null, FrameworkPropertyMetadataOptions.None, c => c.Build()),
        AroundProperty = Art.Property<Checks, bool>(nameof(Around), false, FrameworkPropertyMetadataOptions.None, c => c.Build());

    /// <summary>What LobbyChecks.Compare gave.</summary>
    public LobbyCheck[]? Items { get => (LobbyCheck[]?)GetValue(ItemsProperty); set => SetValue(ItemsProperty, value); }

    public bool Around { get => (bool)GetValue(AroundProperty); set => SetValue(AroundProperty, value); }

    private readonly Canvas _signs = new();

    public Checks() => IsHitTestVisible = false;

    /// <summary>The checks and their lines around the figure come after the rings have locked.</summary>
    public void Appear() => Motion.FadeIn(_signs, 1.2, .9);

    private void Build()
    {
        Children.Clear();
        _signs.Children.Clear();
        if (Items == null) return;
        Children.Add(_signs);
        if (Around) BuildAround(Items);
        else BuildRow(Items);
    }

    private void BuildRow(LobbyCheck[] items)
    {
        bool Full(int i) => items[i].Coin == Coin.Full;
        // The two short ones run into the shade of the medallions.
        AddLine(300, 318, true, new(0, 0), new(1, 0));
        AddLine(802, 820, Full(5), new(1, 0), new(0, 0));
        for (int i = 0; i < items.Length; i++)
        {
            double x = 340 + 88 * i;
            if (i < 5) AddLine(x + 21, x + 67, Full(i) && Full(i + 1));
            Put(_signs, new Layer(Art.Parts(CoinOf(items[i])), keep: false), x, 214);
            var words = new StackPanel { Width = 86 };
            words.Children.Add(Words("CheckName", NameOf(items[i])));
            words.Children.Add(Words("CheckValue", items[i].Short, items[i].Coin == Coin.Bad ? Warm : items[i].Fine ? null : Pale));
            Name(words, items[i]);
            Put(this, words, x - 43, 241);
        }

        void AddLine(double from, double to, bool good, Point? dark = null, Point? light = null)
        {
            var line = new CheckLine { Width = to - from, Good = good };
            if (dark != null) line.OpacityMask = new LinearGradientBrush(Color.FromArgb(155, 0, 0, 0), Color.FromArgb(215, 0, 0, 0), dark.Value, light!.Value);
            Put(_signs, line, from, 214);
        }
    }

    private void BuildAround(LobbyCheck[] items)
    {
        for (int i = 0; i < items.Length; i++)
        {
            int side = i < 3 ? -1 : 1, row = i % 3 - 1;
            double angle = row * 28 * Math.PI / 180, level = 222 + 84 * row;
            var at = new Point(560 + side * 146 * Math.Cos(angle), 222 + 146 * Math.Sin(angle));
            var way = new PathGeometry([new PathFigure(at, [new PolyLineSegment([new(560 + side * 212, level), new(560 + side * 260, level)], true)], false)]);
            Put(_signs, new Layer([new GeometryDrawing(null, new(Art.Ink, 7), way), new GeometryDrawing(null, new(Art.Gold, 1.3), way)], keep: false), 0, 0);
            Put(_signs, new Layer(Art.Parts(CoinOf(items[i]) + "-small"), keep: false), at.X, at.Y);
            var words = new StackPanel { Width = 230 };
            var to = side < 0 ? TextAlignment.Right : TextAlignment.Left;
            var name = Words("Name", NameOf(items[i]));
            (name.FontSize, name.LineHeight, name.TextAlignment) = (20, 24, to);
            var value = Words("Text", LobbyChecks.ForBoth(items[i]), items[i].Fine ? null : Pale);
            (value.LineHeight, value.TextAlignment) = (19.2, to);
            words.Children.Add(name);
            words.Children.Add(value);
            Name(words, items[i]);
            Put(this, words, side < 0 ? 60 : 830, level - 22);
        }
    }

    private static void Put(Canvas on, UIElement e, double left, double top)
    {
        SetLeft(e, left);
        SetTop(e, top);
        on.Children.Add(e);
    }

    // The styles are Theme.xaml's.
    private static TextBlock Words(string style, string text, Brush? colour = null)
    {
        var t = new TextBlock { Text = text };
        t.SetResourceReference(StyleProperty, style);
        if (colour != null) t.Foreground = colour;
        return t;
    }

    private static string CoinOf(LobbyCheck c) => "check-" + c.Coin.ToString().ToLowerInvariant();

    private static string NameOf(LobbyCheck c) => c.Kind == CheckKind.Voice ? L.T("Voice chat") : L.T(c.Kind.ToString());

    // A reader says the check as a whole, not the coin.
    private static void Name(StackPanel words, LobbyCheck c) => AutomationProperties.SetName(words.Children[0], c.Coin switch
    {
        Coin.Full => L.F("{0} {1}, both the same", NameOf(c), c.Short),
        Coin.Bad => L.F("{0} {1}, stops the start", NameOf(c), c.Short),
        _ => $"{NameOf(c)} {c.Short}",
    });
}
