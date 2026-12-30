// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Animation;

namespace Cdmp.Launcher;

/// <summary>Everything that moves asks here. Pictures drawn off screen stand still by themselves: nothing in them is visible to Windows.</summary>
internal static class Motion
{
    private static bool _still;
    private static event Action? Changed;

    /// <summary>The window sets this while a game runs and while it is minimised.</summary>
    public static bool Still
    {
        get => _still;
        set
        {
            if (_still == value) return;
            _still = value;
            Changed?.Invoke();
        }
    }

    /// <summary>For movement that happens once: a screen that changes, the figure that locks.</summary>
    public static bool Allowed => SystemParameters.ClientAreaAnimation && !Still;

    /// <summary>In XAML: l:Motion.TurnsIn="6" turns the element about its middle, once in 6 seconds, endless. Not for elements with a transform of their own.</summary>
    public static readonly DependencyProperty TurnsInProperty = DependencyProperty.RegisterAttached("TurnsIn", typeof(double), typeof(Motion),
        new PropertyMetadata(0.0, (d, _) => Turn((UIElement)d, GetTurnsIn(d))));
    public static double GetTurnsIn(DependencyObject o) => (double)o.GetValue(TurnsInProperty);
    public static void SetTurnsIn(DependencyObject o, double seconds) => o.SetValue(TurnsInProperty, seconds);

    private static void Turn(UIElement e, double seconds)
    {
        var turn = new RotateTransform();
        e.RenderTransformOrigin = new(.5, .5);
        e.RenderTransform = turn;
        Loop(e, turn, RotateTransform.AngleProperty, new DoubleAnimation(0, 360, TimeSpan.FromSeconds(seconds)));
    }

    /// <summary>Runs an endless animation while its owner can be seen. Not where the processor has to draw every picture itself.</summary>
    public static void Loop(UIElement owner, IAnimatable target, DependencyProperty property, DoubleAnimation move)
    {
        move.RepeatBehavior = RepeatBehavior.Forever;
        Timeline.SetDesiredFrameRate(move, 15); // slow enough that nobody sees the steps
        void Update() => target.BeginAnimation(property, owner.IsVisible && Allowed && RenderCapability.Tier > 0 ? move : null);
        owner.IsVisibleChanged += (_, _) =>
        {
            Changed -= Update;
            if (owner.IsVisible) Changed += Update;
            Update();
        };
    }

    /// <summary>Not there for a while, then soft in. At once when movement is off.</summary>
    public static void FadeIn(UIElement e, double after, double seconds)
    {
        if (!Allowed) return;
        static KeyTime At(double s) => KeyTime.FromTimeSpan(TimeSpan.FromSeconds(s));
        e.BeginAnimation(UIElement.OpacityProperty, new DoubleAnimationUsingKeyFrames
        {
            FillBehavior = FillBehavior.Stop,
            KeyFrames = { new DiscreteDoubleKeyFrame(0, At(0)), new DiscreteDoubleKeyFrame(0, At(after)), new SplineDoubleKeyFrame(1, At(after + seconds), new KeySpline(0, 0, .58, 1)) },
        });
    }
}
