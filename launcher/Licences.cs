// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
namespace Cdmp.Launcher;

/// <summary>The texts of the licences page.</summary>
internal static class Licences
{
    /// <summary>GPL-3.0, the licence of the mod and this launcher.</summary>
    public static string Own => Read("licence.own.txt");

    /// <summary>What is built into them, each with its own licence, the two fonts included.</summary>
    public static string Others => Read("licence.others.txt");

    /// <summary>The part of Others about the two fonts, its last one: the SIL Open Font License.</summary>
    public static string Fonts => Others[Others.IndexOf("Marcellus and Alegreya Sans")..];

    private static string Read(string name)
    {
        using var r = new StreamReader(typeof(Licences).Assembly.GetManifestResourceStream(name)!);
        return r.ReadToEnd();
    }
}
