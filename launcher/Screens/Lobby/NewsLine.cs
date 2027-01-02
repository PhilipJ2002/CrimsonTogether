// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows.Controls;
using System.Windows.Media;

namespace Cdmp.Launcher.Screens;

/// <summary>The one line of the lobby that says what is new, or else what is always said there. It keeps its button, so that keyboard and mouse stay on it.</summary>
internal sealed class NewsLine : Decorator
{
    private readonly Note _note = new();
    private readonly Button _button = new();
    private News? _said;

    /// <summary>Of its words.</summary>
    public double Size { set => _note.FontSize = value; }

    public NewsLine()
    {
        Child = _note;
        TextBlock.SetTextAlignment(this, System.Windows.TextAlignment.Center);
        _button.Click += (_, _) => _said?.Press?.Invoke();
    }

    public void Say(News? news, string otherwise = "", string colour = "Soft")
    {
        _said = news;
        (_note.Kind, _note.Text, _button.Content) = (news?.Kind ?? NoteKind.None, news?.Text ?? otherwise, news?.Button);
        _note.Content = news?.Button == null ? null : _button;
        _note.SetResourceReference(Control.ForegroundProperty, news == null ? colour : news.Kind == NoteKind.Bad ? "Warm" : "Ivory");
    }
}
