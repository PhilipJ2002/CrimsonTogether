// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Runtime.InteropServices;
using System.Windows;

namespace Cdmp.Launcher;

/// <summary>The clipboard. The tests put stand-ins here: they neither read nor change the player's own.</summary>
internal static class ClipText
{
    internal static Func<string> Get = Clipboard.GetText;
    internal static Action<string> Set = text => Clipboard.SetDataObject(text, true);

    /// <summary>The text in it; "" = none, or another program holds it just now.</summary>
    public static string Read()
    {
        try { return Get(); }
        catch (ExternalException) { return ""; }
    }

    public static Task<Outcome> WriteAsync(string text)
    {
        try { Set(text); }
        catch (ExternalException) { return Task.FromResult(new Outcome(false, L.T("Another program is using the clipboard. Try again in a moment."))); }
        return Task.FromResult(new Outcome(true, ""));
    }
}
