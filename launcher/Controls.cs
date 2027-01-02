// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Automation.Peers;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Media;

namespace Cdmp.Launcher;

/// <summary>What the templates of Theme.xaml need to know and ordinary controls have no property for.</summary>
internal static class Ui
{
    private static DependencyProperty Attach<T>(string name, T value) =>
        DependencyProperty.RegisterAttached(name, typeof(T), typeof(Ui), new FrameworkPropertyMetadata(value));

    /// <summary>The drawn ground of a button, row or small window: a "ground-..." key of Art.xaml. It stretches; take the file nearest in size.</summary>
    public static readonly DependencyProperty GroundProperty = Attach("Ground", "");
    public static string GetGround(DependencyObject o) => (string)o.GetValue(GroundProperty);
    public static void SetGround(DependencyObject o, string key) => o.SetValue(GroundProperty, key);

    /// <summary>Under the mouse. Its own property, so that the page of parts can show it without a mouse.</summary>
    public static readonly DependencyProperty OverProperty = Attach("Over", false);
    public static bool GetOver(DependencyObject o) => (bool)o.GetValue(OverProperty);
    public static void SetOver(DependencyObject o, bool on) => o.SetValue(OverProperty, on);

    /// <summary>Pressed.</summary>
    public static readonly DependencyProperty DownProperty = Attach("Down", false);
    public static bool GetDown(DependencyObject o) => (bool)o.GetValue(DownProperty);
    public static void SetDown(DependencyObject o, bool on) => o.SetValue(DownProperty, on);

    /// <summary>Text field: the grey words while it is empty.</summary>
    public static readonly DependencyProperty HintProperty = Attach("Hint", "");
    public static string GetHint(DependencyObject o) => (string)o.GetValue(HintProperty);
    public static void SetHint(DependencyObject o, string hint) => o.SetValue(HintProperty, hint);

    /// <summary>Text field: what is in it is not allowed (red line; say why in a Note below).</summary>
    public static readonly DependencyProperty WrongProperty = Attach("Wrong", false);
    public static bool GetWrong(DependencyObject o) => (bool)o.GetValue(WrongProperty);
    public static void SetWrong(DependencyObject o, bool on) => o.SetValue(WrongProperty, on);
}

/// <summary>Reads a drawn text to screen readers.</summary>
internal sealed class TextPeer(FrameworkElement owner, Func<string> text) : FrameworkElementAutomationPeer(owner)
{
    protected override string GetNameCore() => base.GetNameCore() is { Length: > 0 } name ? name : text();
    protected override AutomationControlType GetAutomationControlTypeCore() => AutomationControlType.Text;
}

/// <summary>
/// Text in the title font, with the letter spacing and line height WPF's TextBlock does not have (both in parts of the
/// font size, as in BUILD.md). Wraps at spaces. Everything else inherits as in a TextBlock.
/// </summary>
internal sealed class Spaced : FrameworkElement
{
    private const FrameworkPropertyMetadataOptions Layout = FrameworkPropertyMetadataOptions.AffectsMeasure | FrameworkPropertyMetadataOptions.AffectsRender;
    private static DependencyProperty Make<T>(string name, T value) =>
        DependencyProperty.Register(name, typeof(T), typeof(Spaced), new FrameworkPropertyMetadata(value, Layout));

    public static readonly DependencyProperty TextProperty = Make("Text", "");
    public static readonly DependencyProperty SpacingProperty = Make("Spacing", 0.0);
    public static readonly DependencyProperty LineHeightProperty = Make("LineHeight", 1.2);
    public static readonly DependencyProperty CapitalsProperty = Make("Capitals", false);
    public static readonly DependencyProperty TextAlignmentProperty = Make("TextAlignment", TextAlignment.Left);
    public static readonly DependencyProperty FontFamilyProperty = TextElement.FontFamilyProperty.AddOwner(typeof(Spaced));
    public static readonly DependencyProperty FontSizeProperty = TextElement.FontSizeProperty.AddOwner(typeof(Spaced));
    public static readonly DependencyProperty FontWeightProperty = TextElement.FontWeightProperty.AddOwner(typeof(Spaced));
    public static readonly DependencyProperty ForegroundProperty = TextElement.ForegroundProperty.AddOwner(typeof(Spaced));

    public string Text { get => (string)GetValue(TextProperty); set => SetValue(TextProperty, value); }
    public double Spacing { get => (double)GetValue(SpacingProperty); set => SetValue(SpacingProperty, value); }
    public double LineHeight { get => (double)GetValue(LineHeightProperty); set => SetValue(LineHeightProperty, value); }
    public bool Capitals { get => (bool)GetValue(CapitalsProperty); set => SetValue(CapitalsProperty, value); }
    public TextAlignment TextAlignment { get => (TextAlignment)GetValue(TextAlignmentProperty); set => SetValue(TextAlignmentProperty, value); }
    public FontFamily FontFamily { get => (FontFamily)GetValue(FontFamilyProperty); set => SetValue(FontFamilyProperty, value); }
    public double FontSize { get => (double)GetValue(FontSizeProperty); set => SetValue(FontSizeProperty, value); }
    public FontWeight FontWeight { get => (FontWeight)GetValue(FontWeightProperty); set => SetValue(FontWeightProperty, value); }
    public Brush Foreground { get => (Brush)GetValue(ForegroundProperty); set => SetValue(ForegroundProperty, value); }

    private readonly List<(List<(string Letter, double X)> Letters, double Width)> _lines = [];

    private FormattedText Format(string s) => new(s, CultureInfo.InvariantCulture, FlowDirection.LeftToRight,
        new Typeface(FontFamily, FontStyles.Normal, FontWeight, FontStretches.Normal), FontSize, Foreground, VisualTreeHelper.GetDpi(this).PixelsPerDip);

    protected override Size MeasureOverride(Size room)
    {
        _lines.Clear();
        double extra = Spacing * FontSize, space = Format(" ").WidthIncludingTrailingWhitespace + extra;
        List<(string, double)> line = [];
        double x = 0;
        foreach (var word in (Capitals ? Text.ToUpper(CultureInfo.CurrentCulture) : Text ?? "").Split(' '))
        {
            var letters = StringInfo.ParseCombiningCharacters(word);
            double Width(int from, int to) => Format(word[from..to]).WidthIncludingTrailingWhitespace;
            double wide = Width(0, word.Length) + letters.Length * extra;
            if (line.Count > 0)
            {
                if (x + space + wide <= room.Width + .5) x += space;
                else
                {
                    _lines.Add((line, x));
                    (line, x) = ([], 0);
                }
            }
            for (int i = 0; i < letters.Length; i++)
            {
                int end = i + 1 < letters.Length ? letters[i + 1] : word.Length;
                // Measured with everything before it: so the font's own kerning stays.
                line.Add((word[letters[i]..end], x + Width(0, end) - Width(letters[i], end) + i * extra));
            }
            x += wide;
        }
        _lines.Add((line, x));
        return new(Math.Min(room.Width, Math.Ceiling(_lines.Max(l => l.Width))), Math.Round(_lines.Count * LineHeight * FontSize, 1));
    }

    protected override void OnRender(DrawingContext dc)
    {
        var dpi = VisualTreeHelper.GetDpi(this).DpiScaleY;
        double y = 0, high = LineHeight * FontSize;
        foreach (var (letters, width) in _lines)
        {
            double left = TextAlignment switch { TextAlignment.Center => (ActualWidth - width) / 2, TextAlignment.Right => ActualWidth - width, _ => 0 };
            foreach (var (letter, x) in letters)
            {
                var text = Format(letter);
                // The line's middle is the letters' middle; a baseline between two pixels would look soft.
                double baseline = Math.Round((y + (high - text.Height) / 2 + text.Baseline) * dpi) / dpi;
                dc.DrawText(text, new(left + x, baseline - text.Baseline));
            }
            y += high;
        }
    }

    protected override AutomationPeer OnCreateAutomationPeer() => new TextPeer(this, () => Text);
}

/// <summary>
/// A small drawing in a line of text or on a button: Key="tick", warning, waiting (turns), chevron, chevron-back, diamond,
/// drop-arrow, lobby-both, lobby-alone, switch-on, switch-off, check-..., sign-sun, sign-moon. As large as its file; Height makes it
/// larger or smaller.
/// </summary>
internal sealed class Sign : FrameworkElement
{
    private const FrameworkPropertyMetadataOptions Layout = FrameworkPropertyMetadataOptions.AffectsMeasure | FrameworkPropertyMetadataOptions.AffectsRender;

    public static readonly DependencyProperty KeyProperty = Art.Property<Sign, string?>(nameof(Key), null, Layout, s => Motion.SetTurnsIn(s, s.Key == "waiting" ? 6 : 0));
    public string? Key { get => (string?)GetValue(KeyProperty); set => SetValue(KeyProperty, value); }

    public static readonly DependencyProperty ColourProperty = Art.Property<Sign, Brush?>(nameof(Colour), null);
    /// <summary>One colour for all of it; null = its own colours.</summary>
    public Brush? Colour { get => (Brush?)GetValue(ColourProperty); set => SetValue(ColourProperty, value); }

    public Sign() => IsHitTestVisible = false;

    private static Rect Box(string key) => Art.Piece(key).Children[0].Bounds;
    private double Scale(Rect box) => double.IsNaN(Height) ? 1 : Height / box.Height;

    protected override Size MeasureOverride(Size room)
    {
        if (string.IsNullOrEmpty(Key)) return default;
        var box = Box(Key);
        return new(box.Width * Scale(box), box.Height * Scale(box));
    }

    protected override void OnRender(DrawingContext dc)
    {
        if (string.IsNullOrEmpty(Key)) return;
        var box = Box(Key);
        double k = Scale(box);
        dc.PushTransform(new MatrixTransform(k, 0, 0, k, (ActualWidth - box.Width * k) / 2 - box.X * k, (ActualHeight - box.Height * k) / 2 - box.Y * k));
        foreach (var part in Art.Parts(Key))
        {
            if (Colour == null || part is not GeometryDrawing one)
            {
                dc.DrawDrawing(part);
                continue;
            }
            var pen = one.Pen?.Clone();
            if (pen != null) pen.Brush = Colour;
            dc.DrawGeometry(one.Brush == null ? null : Colour, pen, one.Geometry);
        }
        dc.Pop();
    }
}

internal enum NoteKind { None, Good, Bad, Wait }

/// <summary>A sign and some words: "Ready" under a name, the news line, what is wrong with a field, the footer. Content = a small button after it.</summary>
internal sealed class Note : ContentControl
{
    public static readonly DependencyProperty KindProperty = DependencyProperty.Register("Kind", typeof(NoteKind), typeof(Note), new(NoteKind.None));
    /// <summary>Tick, "!" or the turning ring.</summary>
    public NoteKind Kind { get => (NoteKind)GetValue(KindProperty); set => SetValue(KindProperty, value); }

    public static readonly DependencyProperty TextProperty = DependencyProperty.Register("Text", typeof(string), typeof(Note), new("", (d, _) =>
        // A screen reader says what is new, when it has finished its sentence (LiveSetting in the style).
        UIElementAutomationPeer.FromElement((Note)d)?.RaiseAutomationEvent(AutomationEvents.LiveRegionChanged)));
    public string Text { get => (string)GetValue(TextProperty); set => SetValue(TextProperty, value); }

    public static readonly DependencyProperty SignBrushProperty = DependencyProperty.Register("SignBrush", typeof(Brush), typeof(Note));
    /// <summary>Colour of tick and ring; the "!" keeps its red.</summary>
    public Brush? SignBrush { get => (Brush?)GetValue(SignBrushProperty); set => SetValue(SignBrushProperty, value); }

    protected override AutomationPeer OnCreateAutomationPeer() => new TextPeer(this, () => Text);
}

/// <summary>A drawn row: sign, title over note, then Content on the right. It is no button; RowButton is.</summary>
internal sealed class Row : ContentControl
{
    private static DependencyProperty Make<T>(string name, T value) =>
        DependencyProperty.Register(name, typeof(T), typeof(Row), new FrameworkPropertyMetadata(value, FrameworkPropertyMetadataOptions.AffectsMeasure));

    public static readonly DependencyProperty GoldProperty = Make("Gold", false);
    public static readonly DependencyProperty TitleProperty = Make("Title", "");
    public static readonly DependencyProperty TitleSizeProperty = Make("TitleSize", 21.0);
    public static readonly DependencyProperty NoteProperty = Make<object?>("Note", null);
    public static readonly DependencyProperty NoteSizeProperty = Make("NoteSize", 16.0);
    public static readonly DependencyProperty SignProperty = Make("Sign", "");
    public static readonly DependencyProperty SignSizeProperty = Make("SignSize", 54.0);
    public static readonly DependencyProperty BelowProperty = Make<object?>("Below", null);

    /// <summary>The one row on a screen where the player should act.</summary>
    public bool Gold { get => (bool)GetValue(GoldProperty); set => SetValue(GoldProperty, value); }
    public string Title { get => (string)GetValue(TitleProperty); set => SetValue(TitleProperty, value); }
    public double TitleSize { get => (double)GetValue(TitleSizeProperty); set => SetValue(TitleSizeProperty, value); }
    /// <summary>Text, or something else such as a Note.</summary>
    public object? Note { get => GetValue(NoteProperty); set => SetValue(NoteProperty, value); }
    /// <summary>17 is set in Medium: the text of a large gold row.</summary>
    public double NoteSize { get => (double)GetValue(NoteSizeProperty); set => SetValue(NoteSizeProperty, value); }
    /// <summary>"sign-sun" (Host) or "sign-moon" (Join): who is meant.</summary>
    public string Sign { get => (string)GetValue(SignProperty); set => SetValue(SignProperty, value); }
    public double SignSize { get => (double)GetValue(SignSizeProperty); set => SetValue(SignSizeProperty, value); }
    /// <summary>Under title and Content, over the whole width.</summary>
    public object? Below { get => GetValue(BelowProperty); set => SetValue(BelowProperty, value); }
}

/// <summary>A drawn row that leads somewhere. The properties of Row, and a chevron.</summary>
internal sealed class RowButton : Button
{
    public static readonly DependencyProperty GoldProperty = Row.GoldProperty.AddOwner(typeof(RowButton));
    public static readonly DependencyProperty TitleProperty = Row.TitleProperty.AddOwner(typeof(RowButton));
    public static readonly DependencyProperty TitleSizeProperty = Row.TitleSizeProperty.AddOwner(typeof(RowButton));
    public static readonly DependencyProperty NoteProperty = Row.NoteProperty.AddOwner(typeof(RowButton));
    public static readonly DependencyProperty NoteSizeProperty = Row.NoteSizeProperty.AddOwner(typeof(RowButton));
    public static readonly DependencyProperty SignProperty = Row.SignProperty.AddOwner(typeof(RowButton));
    public static readonly DependencyProperty SignSizeProperty = Row.SignSizeProperty.AddOwner(typeof(RowButton));
    public static readonly DependencyProperty ChevronProperty = DependencyProperty.Register("Chevron", typeof(double), typeof(RowButton), new(0.0));  // 0, as in every Row, is none; the style says 22

    public bool Gold { get => (bool)GetValue(GoldProperty); set => SetValue(GoldProperty, value); }
    public string Title { get => (string)GetValue(TitleProperty); set => SetValue(TitleProperty, value); }
    public double TitleSize { get => (double)GetValue(TitleSizeProperty); set => SetValue(TitleSizeProperty, value); }
    public object? Note { get => GetValue(NoteProperty); set => SetValue(NoteProperty, value); }
    public double NoteSize { get => (double)GetValue(NoteSizeProperty); set => SetValue(NoteSizeProperty, value); }
    public string Sign { get => (string)GetValue(SignProperty); set => SetValue(SignProperty, value); }
    public double SignSize { get => (double)GetValue(SignSizeProperty); set => SetValue(SignSizeProperty, value); }
    /// <summary>Its height: 35 on a large gold row, 31 on two equal ones, 22 on a dark one, 16 on a thin one.</summary>
    public double Chevron { get => (double)GetValue(ChevronProperty); set => SetValue(ChevronProperty, value); }

    protected override AutomationPeer OnCreateAutomationPeer() => new Peer(this);

    /// <summary>A button whose name is what stands on it.</summary>
    private sealed class Peer(RowButton owner) : ButtonAutomationPeer(owner)
    {
        protected override string GetNameCore() =>
            base.GetNameCore() is { Length: > 0 } name ? name : string.Join(". ", new[] { owner.Title, owner.Note as string }.Where(t => !string.IsNullOrEmpty(t))).Replace("..", ".");
    }
}

/// <summary>
/// A small window over the launcher: Title, Content (a text or controls), a gold button Yes and a quiet one No (null = none).
/// Show it with Shell.Ask. Enter is Yes, Escape is No. Derive from it when Yes has work to do first (send logs).
/// </summary>
internal class Dialog : ContentControl
{
    public static readonly DependencyProperty TitleProperty = DependencyProperty.Register("Title", typeof(string), typeof(Dialog), new(""));
    public static readonly DependencyProperty YesProperty = DependencyProperty.Register("Yes", typeof(string), typeof(Dialog));
    public static readonly DependencyProperty NoProperty = DependencyProperty.Register("No", typeof(string), typeof(Dialog));
    public string Title { get => (string)GetValue(TitleProperty); set => SetValue(TitleProperty, value); }
    public string Yes { get => (string)GetValue(YesProperty); set => SetValue(YesProperty, value); }
    public string? No { get => (string?)GetValue(NoProperty); set => SetValue(NoProperty, value); }

    private readonly TaskCompletionSource<bool> _answer = new();
    public Task<bool> Answer => _answer.Task;

    public Dialog()
    {
        SetResourceReference(StyleProperty, typeof(Dialog));  // also for those that derive from it
        // Enter and Escape are the buttons' of this window, not those of the screen below it.
        AccessKeyManager.AddAccessKeyPressedHandler(this, (_, e) =>
        {
            if (e.Handled || e.Scope != null) return;
            (e.Scope, e.Handled) = (this, true);
        });
        Loaded += (_, _) => (GetTemplateChild("Gold") as Button)?.Focus();
    }

    public void Close(bool yes) => _answer.TrySetResult(yes);

    /// <summary>The gold button. False = stay open.</summary>
    protected virtual Task<bool> OnYesAsync() => Task.FromResult(true);

    public override void OnApplyTemplate()
    {
        base.OnApplyTemplate();
        ((Button)GetTemplateChild("Gold")).Click += async (_, _) => { if (await OnYesAsync()) Close(true); };
        ((Button)GetTemplateChild("Quiet")).Click += (_, _) => Close(false);
    }

    protected override AutomationPeer OnCreateAutomationPeer() => new Peer(this);

    private sealed class Peer(Dialog owner) : FrameworkElementAutomationPeer(owner)
    {
        protected override string GetNameCore() => owner.Title;
        protected override AutomationControlType GetAutomationControlTypeCore() => AutomationControlType.Window;
        protected override bool IsDialogCore() => true;
    }
}
