using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using Cdmp.Launcher;

internal sealed partial class Parts : UserControl
{
    public Parts()
    {
        InitializeComponent();
        var heads = new UniformGrid { Columns = 5 };
        foreach (var words in new[] { "Rest", "Mouse over: lighter, pale frame", "Pressed: 12% darker", "Keyboard: pale line, 3px away", "Disabled" })
            heads.Children.Add(new TextBlock { Text = words, Style = Look("Small14"), Margin = new(0, 0, 20, 16) });
        States.Children.Add(heads);
        InFiveStates(() => Big("Go", "Gold button", "ground-go-190x54-101"));
        InFiveStates(() => Big("Dark", "Dark button", "ground-ink-190x54-102"));
        InFiveStates(() => new Button { Content = "Small button" });
        InFiveStates(() => SmallRow("ground-brass-190x54-101", true));
        InFiveStates(() => SmallRow("ground-rest-190x54-100", false));

        Questions.Children.Add(Cdmp.Launcher.Questions.ModIsOff());
        var running = Cdmp.Launcher.Questions.GameIsRunning();
        running.Margin = new(0, 22, 0, 0);
        Ui.SetGround(running, "ground-ink-500x188-62");
        Questions.Children.Add(running);

        Fields.Children.Add(Field("4K7Q-M2XP-9TBD", NoteKind.None, "12 of 16 signs", "Paste"));
        Fields.Children.Add(Field("4K7Q-M2XP-9TBD-3RNW", NoteKind.Wait, "Looking for the lobby", "Stop"));
        Fields.Children.Add(Field("4K7Q-M2XP-9TBD-3RNW", NoteKind.Bad, "Nobody has this lobby open. Ask your friend to press Open the lobby.", "Try again"));
        Fields.Children.Add(Field("4K7Q-M2XP-9TBD-3RNW", NoteKind.Bad, "This is your own code. Ask your friend for theirs.", "Paste"));
    }

    private static Style Look(string key) => (Style)Application.Current.FindResource(key);

    private static Button Big(string look, string text, string ground)
    {
        var b = new Button { Content = text, Style = Look(look), MinWidth = 190, MinHeight = 54, FontSize = 21 };
        Ui.SetGround(b, ground);
        return b;
    }

    private static RowButton SmallRow(string ground, bool gold)
    {
        var b = new RowButton { Title = "Row", TitleSize = 18, Gold = gold, Chevron = 16, MinHeight = 54, Padding = new(16, 7, 26, 7) };
        Ui.SetGround(b, ground);
        return b;
    }

    private void InFiveStates(Func<Control> make)
    {
        var line = new UniformGrid { Columns = 5 };
        States.Children.Add(line);
        for (int i = 0; i < 5; i++)
        {
            var one = make();
            if (one is Button and not RowButton) one.HorizontalAlignment = HorizontalAlignment.Left;
            Ui.SetOver(one, i == 1);
            Ui.SetDown(one, i == 2);
            one.IsEnabled = i != 4;
            var place = new Grid { Margin = new(0, 0, 20, 16), HorizontalAlignment = one.HorizontalAlignment, Children = { one } };
            // what WPF lays over the control when the keyboard is on it
            if (i == 3) place.Children.Add(new Control { Style = one.FocusVisualStyle });
            line.Children.Add(place);
        }
    }

    private static UIElement Field(string code, NoteKind kind, string says, string button)
    {
        var note = new Note
        {
            Kind = kind, Text = says, FontWeight = FontWeights.Medium, HorizontalContentAlignment = HorizontalAlignment.Left,
            Foreground = (Brush)Application.Current.FindResource(kind == NoteKind.Bad ? "Warm" : kind == NoteKind.Wait ? "PaleGold" : "Ivory"),
        };
        var right = new Button { Content = button, Margin = new(18, 0, 0, 0) };
        DockPanel.SetDock(right, Dock.Right);
        return new StackPanel
        {
            Width = 472, Height = 176, HorizontalAlignment = HorizontalAlignment.Left,
            Children =
            {
                new TextBlock { Text = "Your friend's code", Style = Look("Text"), FontWeight = FontWeights.Medium, Foreground = (Brush)Application.Current.FindResource("Ivory"), Margin = new(0, 0, 0, 5) },
                new TextBox { Style = Look("CodeField82"), Text = code },
                new DockPanel { MinHeight = 44, Margin = new(0, 9, 0, 0), Children = { right, note } },
            },
        };
    }
}
