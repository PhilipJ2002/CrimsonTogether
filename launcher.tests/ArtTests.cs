// Checks for the artwork (Art.xaml, made by art.ps1) and the licence texts.
using System.Windows.Media;
using Cdmp.Launcher;

internal static class ArtTests
{
    public static void Run(Action<bool, string> check)
    {
        _ = System.Windows.Application.Current; // without a window nothing else teaches this process to read resources
        var drawings = Art.Pieces.Keys.Cast<string>().Where(k => Art.Pieces[k] is DrawingGroup).ToArray();
        check(drawings.Length > 100 && drawings.All(k => Art.Piece(k) is { IsFrozen: true, Children.Count: > 1 }), $"art: every drawing is there and frozen ({drawings.Length})");
        // RowGround takes these two groups by their place: one ground, then the gold lines of the looks that have them.
        check(drawings.Where(k => k.StartsWith("ground-")).All(k => Art.Parts(k).Cast<DrawingGroup>().ToArray() is [{ Children: [GeometryDrawing] }, ..] parts
              && parts.Length == (k.StartsWith("ground-brass") || k.StartsWith("ground-go") || k.StartsWith("ground-ink") ? 2 : 1)), "art: the grounds are built as RowGround reads them");
        check(Licences.Own.Contains("GNU GENERAL PUBLIC LICENSE") && Licences.Others.Contains("ThirteenAG") && Licences.Fonts.StartsWith("Marcellus and Alegreya Sans") && Licences.Fonts.Contains("SIL OPEN FONT LICENSE"), "licences: the fonts' too");
    }
}
