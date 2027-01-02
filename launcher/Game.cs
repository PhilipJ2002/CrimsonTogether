// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Security.Cryptography;
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace Cdmp.Launcher;

/// <summary>Finds Crimson Desert and installs or removes the mod in its bin64 folder.</summary>
internal static class Game
{
    public const string SteamAppId = "3321460";
    public const string Exe = "CrimsonDesert.exe";

    /// <summary>The bin64 folder of the Steam install, or null.</summary>
    public static string? Find()
    {
        foreach (var lib in SteamLibraries())
        {
            var manifest = Path.Combine(lib, "steamapps", $"appmanifest_{SteamAppId}.acf");
            if (!File.Exists(manifest)) continue;
            var m = Regex.Match(File.ReadAllText(manifest), "\"installdir\"\\s+\"([^\"]+)\"");
            if (!m.Success) continue;
            var dir = Path.Combine(lib, "steamapps", "common", m.Groups[1].Value);
            var bin = BinFolder(dir);
            if (bin != null) return bin;
        }
        return null;
    }

    /// <summary>The folder with CrimsonDesert.exe, given it or the game's root folder.</summary>
    public static string? BinFolder(string dir)
    {
        if (File.Exists(Path.Combine(dir, Exe))) return dir;
        var bin = Path.Combine(dir, "bin64");
        return File.Exists(Path.Combine(bin, Exe)) ? bin : null;
    }

    private static IEnumerable<string> SteamLibraries()
    {
        var steam = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam", "SteamPath", null) as string
                    ?? Registry.GetValue(@"HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath", null) as string;
        if (steam == null) yield break;
        steam = steam.Replace('/', '\\');
        yield return steam;
        var vdf = Path.Combine(steam, "steamapps", "libraryfolders.vdf");
        if (!File.Exists(vdf)) yield break;
        foreach (Match m in Regex.Matches(File.ReadAllText(vdf), "\"path\"\\s+\"([^\"]+)\""))
            yield return m.Groups[1].Value.Replace(@"\\", @"\");
    }

    // The only game build the mod's offsets are for: kPeTimestamp in src/mod/game/offsets.h
    // (launcher.tests checks the two agree). Any other build and the mod switches its game
    // readers off, so co-op silently does nothing - better to say so before launching.
    // Later game builds have a later stamp, so two stamps also say whose game is older.
    public const uint SupportedPeTimestamp = 0x6B2386B5;
    public const string SupportedBuild = "1.0.0.4090";

    /// <summary>The PE header TimeDateStamp of the exe, or null if it isn't a readable PE file.</summary>
    public static uint? PeTimestamp(string exe)
    {
        try
        {
            using var r = new BinaryReader(File.OpenRead(exe));
            if (r.BaseStream.Length < 0x40 || r.ReadUInt16() != 0x5A4D) return null; // "MZ"
            r.BaseStream.Position = 0x3C;
            long nt = r.ReadUInt32();
            if (nt + 12 > r.BaseStream.Length) return null;
            r.BaseStream.Position = nt;
            if (r.ReadUInt32() != 0x00004550) return null; // "PE\0\0"
            r.BaseStream.Position = nt + 8;
            return r.ReadUInt32();
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }

    /// <summary>The exe's file version, or null.</summary>
    public static string? FileVersion(string bin)
    {
        try { return FileVersionInfo.GetVersionInfo(Path.Combine(bin, Exe)).FileVersion?.Trim() is { Length: > 0 } v ? v : null; }
        catch (FileNotFoundException) { return null; }
    }

    /// <summary>Null when the game in bin is the build the mod supports, else what to tell the player.</summary>
    public static string? BuildProblem(string bin)
    {
        var ts = PeTimestamp(Path.Combine(bin, Exe));
        if (ts == SupportedPeTimestamp) return null;
        // A patch can keep the file version and still move every offset, so the stamp is always shown.
        var which = $"{FileVersion(bin) ?? "?"} (0x{ts ?? 0:X8})";
        // An exe that can't be read is a job for Steam too: it is updating it, or has to repair it.
        return ts > SupportedPeTimestamp
            ? L.F("Your Crimson Desert is version {0}, but the mod only works with {1}. You need a new launcher file.", which, SupportedBuild)
            : L.F("Your Crimson Desert is version {0}, but the mod needs {1}. Let Steam update the game.", which, SupportedBuild);
    }

    // Replaced by the tests: they work on folders of their own, while somebody may be playing on this PC.
    public static Func<bool> Running = () => Process.GetProcessesByName("CrimsonDesert").Length > 0;

    public const string LaunchUrl = "steam://rungameid/" + SteamAppId;
    /// <summary>The game's page in the Steam library, where an update can be started.</summary>
    public const string LibraryUrl = "steam://nav/games/details/" + SteamAppId;
}

/// <summary>Installed = exactly the mod this launcher carries; Different = any other build of it, older or newer.</summary>
internal enum ModState { NotInstalled, Installed, Different, ForeignLoader, Off }

/// <summary>The files the launcher carries (CrimsonTogether.asi and the ASI loader) and puts in bin64.</summary>
internal static class Mod
{
    internal const string AsiName = "CrimsonTogether.asi";
    // The game imports WINMM.dll, so Ultimate ASI Loader goes in as winmm.dll.
    private const string LoaderName = "winmm.dll";

    public static byte[] Payload(string name)
    {
        using var s = typeof(Mod).Assembly.GetManifestResourceStream(name)
                      ?? throw new InvalidOperationException($"missing resource {name}");
        using var m = new MemoryStream();
        s.CopyTo(m);
        return m.ToArray();
    }

    public static string Template(bool host) =>
        System.Text.Encoding.UTF8.GetString(Payload(host ? "template.host.ini" : "template.guest.ini"));

    /// <summary>
    /// The version in a CrimsonTogether.asi's version resource (VS_FIXEDFILEINFO, cmake/cdmp_version.rc.in), or null for
    /// builds before 0.4.6, which have none (they count as older than any versioned build).
    /// </summary>
    public static Version? AsiVersion(byte[] asi)
    {
        // VS_FIXEDFILEINFO: dwSignature 0xFEEF04BD, dwStrucVersion, dwFileVersionMS, dwFileVersionLS.
        ReadOnlySpan<byte> sig = [0xBD, 0x04, 0xEF, 0xFE];
        int at = asi.AsSpan().LastIndexOf(sig);
        if (at < 0 || at + 16 > asi.Length) return null;
        uint ms = BitConverter.ToUInt32(asi, at + 8), ls = BitConverter.ToUInt32(asi, at + 12);
        return new Version((int)(ms >> 16), (int)(ms & 0xFFFF), (int)(ls >> 16));
    }

    public static Version? InstalledVersion(string bin)
    {
        var asi = Path.Combine(bin, AsiName);
        try { return File.Exists(asi) ? AsiVersion(File.ReadAllBytes(asi)) : null; }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }

    public static Version? EmbeddedVersion() => AsiVersion(Payload("payload.CrimsonTogether.asi"));

    /// <summary>LobbyInfo.ModId of the mod this launcher carries.</summary>
    public static readonly string Id = Convert.ToHexStringLower(SHA256.HashData(Payload("payload.CrimsonTogether.asi")))[..16];

    public const string DuplicateSuffix = ".duplicate-off";

    /// <summary>
    /// Two co-op mods in one game take each other's room (a player 12-09: no character, an hour of restarts). Any other
    /// *.asi that is CDMP, the mod this one was made from, or a second copy of ours is renamed to "*.duplicate-off". It may be
    /// part of another installation of the player's: never deleted, and never switched on again from here (the loader only loads
    /// *.asi). Returns the names switched off. Throws when one can't be: the game must not start with two.
    /// </summary>
    public static List<string> SwitchOffDuplicates(string bin)
    {
        var done = new List<string>();
        foreach (var name in AsiFiles(bin).ToList())
        {
            var asi = Path.Combine(bin, name);
            if (name.Equals(AsiName, StringComparison.OrdinalIgnoreCase) || !IsCdmpFile(asi)) continue;
            var off = asi + DuplicateSuffix;
            for (int n = 2; File.Exists(off); n++) off = asi + DuplicateSuffix + n;
            try { File.Move(asi, off); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                throw new InvalidOperationException(L.F("Another co-op mod ({0}) is in the game folder and could not be switched off. Move that file out, then try again.", name));
            }
            done.Add(name);
        }
        return done;
    }

    /// <summary>Every .asi the loader loads, as paths from bin64: those in it and anywhere below its folders scripts, plugins and update.</summary>
    public static IEnumerable<string> AsiFiles(string bin, string pattern = "*.asi") =>
        new[] { "", "scripts", "plugins", "update" }.Select(d => Path.Combine(bin, d)).Where(Directory.Exists)
            .SelectMany(d => Directory.EnumerateFiles(d, pattern, new EnumerationOptions { RecurseSubdirectories = d != bin, AttributesToSkip = 0 }))
            .Select(f => Path.GetRelativePath(bin, f));

    /// <summary>CDMP by its name, its banner (every build since 0.3) or its version information; a copy of this mod by its version information.</summary>
    public static bool IsCdmpFile(string path)
    {
        if (Path.GetFileName(path).Equals("cdmp.asi", StringComparison.OrdinalIgnoreCase)) return true;
        try
        {
            var info = new FileInfo(path);
            if (!info.Exists || info.Length > 64L << 20) return false;
            if (File.ReadAllBytes(path).AsSpan().IndexOf("Crimson Desert Multiplayer"u8) >= 0) return true;
            var v = FileVersionInfo.GetVersionInfo(path);
            return new[] { v.ProductName, v.FileDescription, v.OriginalFilename }.Any(s => s != null && new[] { "CDMP", "Crimson Desert Multiplayer", "Crimson Together" }
                .Any(name => s.Contains(name, StringComparison.OrdinalIgnoreCase)));
        }
        catch (IOException) { return false; }
        catch (UnauthorizedAccessException) { return false; }
    }

    public static ModState State(string bin)
    {
        var loader = Path.Combine(bin, LoaderName);
        if (File.Exists(loader) && !IsOurLoader(loader)) return ModState.ForeignLoader;
        var asi = Path.Combine(bin, AsiName);
        // Switched off (vanilla): the loader only loads *.asi, so CrimsonTogether.asi.off sits there unused, settings kept.
        if (!File.Exists(asi) && File.Exists(asi + OffSuffix)) return ModState.Off;
        if (!File.Exists(asi) || !File.Exists(loader)) return ModState.NotInstalled;
        // Private build: a higher version number is the official mod, which has none of our changes. Start replaces it.
        return SameBytes(asi, Payload("payload.CrimsonTogether.asi")) ? ModState.Installed : ModState.Different;
    }

    public const string OffSuffix = ".off";

    public static bool IsOurLoader(string path) => SameBytes(path, Payload("payload.winmm.dll"));

    /// <summary>
    /// Vanilla mode: renames CrimsonTogether.asi to CrimsonTogether.asi.off, so the game starts without co-op. The loader, CrimsonTogether.ini and the
    /// logs stay; Install puts the mod back. Without the mod there are no co-op hooks at all (nothing for a patch to break).
    /// </summary>
    public static void TurnOff(string bin)
    {
        ThrowIfRunning();
        SwitchOffDuplicates(bin);
        var asi = Path.Combine(bin, AsiName);
        if (!File.Exists(asi)) return;
        var off = asi + OffSuffix;
        if (File.Exists(off)) File.Delete(off);
        File.Move(asi, off);
    }

    /// <summary>a > b, where null (no version resource) is older than anything versioned.</summary>
    public static bool IsNewer(Version? a, Version? b) => a != null && (b == null || a > b);

    /// <summary>Puts the carried mod in place of whatever CrimsonTogether.asi is there, and turns it on.</summary>
    public static void Install(string bin)
    {
        ThrowIfRunning();
        if (State(bin) == ModState.ForeignLoader) throw new InvalidOperationException(ForeignLoaderText);
        var path = Path.Combine(bin, AsiName);
        Write(path, Payload("payload.CrimsonTogether.asi"));
        if (File.Exists(path + OffSuffix)) File.Delete(path + OffSuffix);  // installed = on
        var loader = Path.Combine(bin, LoaderName);
        if (!File.Exists(loader)) Write(loader, Payload("payload.winmm.dll"));
    }

    /// <summary>
    /// A file in the game folder, in one step: a full disk or a launcher closed in the middle must leave no half of one. Half a
    /// winmm.dll would count as another mod's, and with half a CrimsonTogether.ini the mod goes by its own defaults.
    /// </summary>
    public static void Write(string path, byte[] data)
    {
        var part = path + PartSuffix;
        try
        {
            File.WriteAllBytes(part, data);
            try { File.Move(part, path, overwrite: true); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { throw new IOException($"{Path.GetFileName(path)}: {e.Message}", e); }
        }
        catch
        {
            File.Delete(part);
            throw;
        }
    }

    private const string PartSuffix = ".part";

    /// <summary>Removes what we installed. CrimsonTogether.ini and the logs stay.</summary>
    public static void Remove(string bin)
    {
        ThrowIfRunning();
        var asi = Path.Combine(bin, AsiName);
        if (File.Exists(asi)) File.Delete(asi);
        // What the mod's own auto-update (src/mod/updater.cpp) or a launcher closed in the middle of Write may have left.
        foreach (var leftover in new[] { asi + ".new", asi + ".old", asi + OffSuffix, asi + PartSuffix })
            if (File.Exists(leftover)) File.Delete(leftover);
        var loader = Path.Combine(bin, LoaderName);
        // Never someone else's winmm.dll. CDMP brings the very same file, so it also stays while there is any other .asi, on or off.
        if (File.Exists(loader) && IsOurLoader(loader) && !AsiFiles(bin, "*.asi*").Any()) File.Delete(loader);
    }

    public static string ForeignLoaderText =>
        L.T("Another mod's winmm.dll is in the game folder. Move it out: ours loads .asi files as well.");

    private static void ThrowIfRunning()
    {
        if (Game.Running()) throw new InvalidOperationException(L.T("Close Crimson Desert first (its files are locked while it runs)."));
    }

    internal static bool SameBytes(string path, byte[] data)
    {
        try { return new FileInfo(path).Length == data.Length && File.ReadAllBytes(path).AsSpan().SequenceEqual(data); }
        catch (IOException) { return false; }
        catch (UnauthorizedAccessException) { return false; }
    }
}
