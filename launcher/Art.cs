// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
// Draws the pieces of Art.xaml, which art.ps1 makes from the design's drawings: no shape is written here by hand.
using System.Windows;
using System.Windows.Media;

namespace Cdmp.Launcher;

internal static class Art
{
    public static readonly ResourceDictionary Pieces = new() { Source = new("/CrimsonTogether;component/Art.xaml", UriKind.Relative) };

    /// <summary>A drawing by its file name. Child 0 is the invisible box of the file, then come its groups and paths.</summary>
    public static DrawingGroup Piece(string name) => Pieces[name] as DrawingGroup ?? throw new ArgumentException($"There is no artwork \"{name}\" in Art.xaml.");

    public static IEnumerable<Drawing> Parts(string name) => Piece(name).Children.Skip(1);

    public static Brush Brush(uint argb)
    {
        var b = new SolidColorBrush(Color.FromArgb((byte)(argb >> 24), (byte)(argb >> 16), (byte)(argb >> 8), (byte)argb));
        b.Freeze();
        return b;
    }

    public static readonly Brush Ink = Brush(0xFF08080A), Gold = Brush(0xFFD3B77F), Soft = Brush(0xFFC3BCAD);

    public static DependencyProperty Property<TOwner, T>(string name, T initial, FrameworkPropertyMetadataOptions options = FrameworkPropertyMetadataOptions.AffectsRender, Action<TOwner>? changed = null) where TOwner : DependencyObject =>
        DependencyProperty.Register(name, typeof(T), typeof(TOwner), new FrameworkPropertyMetadata(initial, options, changed == null ? null : (o, _) => changed((TOwner)o)));
}

/// <summary>Drawings around the element's own 0, 0. With keep they stay as a picture, as sharp as the screen, and are not drawn anew when something above or below them moves.</summary>
internal class Layer : FrameworkElement
{
    // WPF makes the picture this much larger by itself.
    private static readonly double Primary = VisualTreeHelper.GetDpi(new DrawingVisual()).PixelsPerDip;

    private readonly bool _keep;
    protected IEnumerable<Drawing> Drawings = [];

    public Layer(IEnumerable<Drawing> drawings, bool keep = true) : this(keep) => Drawings = drawings.ToArray();

    protected Layer(bool keep)
    {
        IsHitTestVisible = false;
        _keep = keep;
        Loaded += (_, _) => Keep();
    }

    protected override void OnDpiChanged(DpiScale oldDpi, DpiScale newDpi) => Keep();

    private void Keep()
    {
        if (_keep) CacheMode = new BitmapCache(VisualTreeHelper.GetDpi(this).PixelsPerDip / Primary) { SnapsToDevicePixels = true };
    }

    protected override void OnRender(DrawingContext dc)
    {
        foreach (var d in Drawings) dc.DrawDrawing(d);
    }
}

/// <summary>The black brush strokes that carry the texts of a screen: Key="ink-Here". Lies at 0, 0 of the window.</summary>
internal sealed class InkPanel() : Layer(true)
{
    public static readonly DependencyProperty KeyProperty = Art.Property<InkPanel, string?>(nameof(Key), null, changed: p => p.Drawings = string.IsNullOrEmpty(p.Key) ? [] : Art.Parts(p.Key));
    public string? Key { get => (string?)GetValue(KeyProperty); set => SetValue(KeyProperty, value); }
}

/// <summary>
/// The torn, hatched ground of a row or a framed button: Key="ground-go-236x60-38". It fills its place, whatever the size of the file,
/// and a tear may stand out to the right. Two rows on one screen never share a file. Disabled, it takes the disabled look by itself.
/// </summary>
internal sealed class RowGround : FrameworkElement
{
    private static readonly Brush White9 = Art.Brush(0x17FFFFFF), PaleLine = Art.Brush(0xFFFFF0CC), Hatch = MakeHatch();
    private static readonly Brush Off = GroundOf("ground-off-190x54-100").Brush;

    public static readonly DependencyProperty KeyProperty = Art.Property<RowGround, string?>(nameof(Key), null);
    public static readonly DependencyProperty OverProperty = Art.Property<RowGround, bool>(nameof(Over), false);
    public static readonly DependencyProperty DownProperty = Art.Property<RowGround, bool>(nameof(Down), false);

    public string? Key { get => (string?)GetValue(KeyProperty); set => SetValue(KeyProperty, value); }

    /// <summary>The mouse is over the control this belongs to.</summary>
    public bool Over { get => (bool)GetValue(OverProperty); set => SetValue(OverProperty, value); }

    /// <summary>The control this belongs to is pressed.</summary>
    public bool Down { get => (bool)GetValue(DownProperty); set => SetValue(DownProperty, value); }

    public RowGround() => IsEnabledChanged += (_, _) => InvalidateVisual();

    protected override void OnRender(DrawingContext dc)
    {
        if (string.IsNullOrEmpty(Key) || ActualWidth <= 0 || ActualHeight <= 0) return;
        var file = Art.Piece(Key);
        var box = file.Children[0].Bounds;
        var ground = GroundOf(Key);
        var shape = ground.Geometry.Clone();
        shape.Transform = new ScaleTransform(ActualWidth / box.Width, ActualHeight / box.Height);
        shape.Freeze();

        bool gold = Key.StartsWith("ground-brass") || Key.StartsWith("ground-go"), over = Over && !Down && IsEnabled;
        double light = !IsEnabled ? 1 : Down ? .88 : !Over ? 1 : gold ? 1.05 : 1.16;
        dc.DrawGeometry(Lit(IsEnabled ? ground.Brush : Off, light), null, shape);
        dc.DrawGeometry(Hatch, null, shape);
        dc.PushClip(shape); // the gold lines tear off with the row
        if (file.Children.Count > 2 && IsEnabled)
        {
            // Lines keep their thickness and their distance from the edge they belong to.
            double X(double x) => x < box.Width / 2 ? x : x + ActualWidth - box.Width;
            double Y(double y) => y < box.Height / 2 ? y : y + ActualHeight - box.Height;
            foreach (GeometryDrawing line in ((DrawingGroup)file.Children[2]).Children)
            {
                var r = line.Geometry.Bounds;
                var brush = Lit(line.Brush, light);
                if (over) { brush = PaleLine.Clone(); brush.Opacity = ((SolidColorBrush)line.Brush).Color.ScA; }
                dc.DrawRectangle(brush, null, new Rect(new Point(X(r.Left), Y(r.Top)), new Point(X(r.Right), Y(r.Bottom))));
            }
        }
        else dc.DrawRectangle(White9, null, new Rect(2, .8, ActualWidth, .9));
        dc.Pop();
    }

    private static GeometryDrawing GroundOf(string piece) => (GeometryDrawing)((DrawingGroup)Art.Piece(piece).Children[1]).Children[0];

    private static Brush Lit(Brush brush, double by)
    {
        if (by == 1) return brush;
        Color Lit(Color c) => Color.FromArgb(c.A, (byte)Math.Min(255, c.R * by), (byte)Math.Min(255, c.G * by), (byte)Math.Min(255, c.B * by));
        var lit = brush.Clone();
        if (lit is SolidColorBrush one) one.Color = Lit(one.Color);
        else foreach (var stop in ((GradientBrush)lit).GradientStops) stop.Color = Lit(stop.Color);
        lit.Freeze();
        return lit;
    }

    private static DrawingBrush MakeHatch()
    {
        var tile = new Rect(0, 0, 4, 4); // half of what BUILD.md says: the pictures have it as fine as this
        var b = new DrawingBrush(new DrawingGroup
        {
            Children =
            {
                new GeometryDrawing(Art.Brush(0x42000000), null, new RectangleGeometry(new(0, 0, 1.3, 4))),
                new GeometryDrawing(Art.Brush(0x07FFFFFF), null, new RectangleGeometry(new(1.3, 0, .7, 4))),
            },
        })
        { TileMode = TileMode.Tile, Viewport = tile, ViewportUnits = BrushMappingMode.Absolute, Viewbox = tile, ViewboxUnits = BrushMappingMode.Absolute, Transform = new RotateTransform(-45) };
        b.Freeze();
        return b;
    }
}

/// <summary>The soft dark round behind a medallion, so that it stands out from the picture. Centre at Canvas.Left and Top.</summary>
internal sealed class Halo : FrameworkElement
{
    private static readonly Brush
        Shade = Radial((.5, 0xD108080A), (.72, 0x8008080A), (1, 0x0008080A)),
        Glow = Radial((0, 0x57A27F49), (.45, 0x217C6641), (1, 0x007C6641));

    public static readonly DependencyProperty RadiusProperty = Art.Property<Halo, double>(nameof(Radius), 0);
    public double Radius { get => (double)GetValue(RadiusProperty); set => SetValue(RadiusProperty, value); }

    /// <summary>The light behind the figure instead of the shade.</summary>
    public bool Light { get; init; }

    public Halo() => IsHitTestVisible = false;

    protected override void OnRender(DrawingContext dc) => dc.DrawEllipse(Light ? Glow : Shade, null, default, Radius, Radius);

    private static Brush Radial(params (double At, uint Colour)[] stops)
    {
        var b = new RadialGradientBrush(new GradientStopCollection(stops.Select(s => new GradientStop(((SolidColorBrush)Art.Brush(s.Colour)).Color, s.At))));
        b.Freeze();
        return b;
    }
}
