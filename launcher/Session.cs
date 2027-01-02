// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;

namespace Cdmp.Launcher;

/// <summary>Room codes in the mod's format (src/common/room_code.cpp): 16 Crockford base32 characters.</summary>
internal static class RoomCode
{
    private const string Alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

    public static string New()
    {
        var sb = new StringBuilder(16);
        for (int i = 0; i < 16; i++) sb.Append(Alphabet[RandomNumberGenerator.GetInt32(32)]);
        return sb.ToString();
    }

    /// <summary>The canonical code from what someone typed or pasted, or null. Same rules as the mod.</summary>
    public static string? Normalize(string? text)
    {
        if (text == null) return null;
        var sb = new StringBuilder(16);
        foreach (var raw in text)
        {
            if (raw is '-' or ' ' or '\t') continue;
            var c = char.ToUpperInvariant(raw);
            c = c switch { 'O' => '0', 'I' or 'L' => '1', _ => c };
            if (Alphabet.IndexOf(c) < 0) return null;
            sb.Append(c);
        }
        return sb.Length == 16 ? sb.ToString() : null;
    }

    /// <summary>The last whole invite in a text, its code and address: a copied chat has older ones above it. Without one, the text as it is.</summary>
    internal static string Newest(string text) =>
        Regex.Matches(text, @"(?<!\w)(\w{4}-\w{4}-\w{4}-\w{4})\s+(\d{1,3}(?:\.\d{1,3}){3})(?!\.?\w)")
            .LastOrDefault(m => Normalize(m.Groups[1].Value) != null && Line.OfFriend(m.Groups[2].Value))?.Value ?? text;

    /// <summary>The code in what someone typed or pasted: the code alone, or a whole invite (Model.Invite) with it.</summary>
    public static string? Find(string? text) => FindIn(Newest(text ?? ""));

    private static string? FindIn(string text) =>
        // Without its lines only when there is none with them: a word of 16 letters looks the same.
        Normalize(text.Trim()) ?? Regex.Matches(text, @"(?<!\w)\w{4}(-?)\w{4}\1\w{4}\1\w{4}(?!\w)").OrderByDescending(m => m.Groups[1].Length).Select(m => Normalize(m.Value)).FirstOrDefault(c => c != null);

    /// <summary>In groups of four; also a code that is not complete yet.</summary>
    public static string Format(string code) => string.Join("-", code.Chunk(4).Select(c => new string(c)));

    /// <summary>What counts of something typed into the field for a code: at most 16 signs, everything else left out.</summary>
    public static string Signs(string typed) =>
        new([.. typed.ToUpperInvariant().Select(c => c switch { 'O' => '0', 'I' or 'L' => '1', _ => c }).Where(Alphabet.Contains).Take(16)]);
}

/// <summary>Edits CrimsonTogether.ini keys in place, keeping the comments of the template.</summary>
internal static class Ini
{
    public static string Set(string text, string section, string key, string value)
    {
        var lines = text.Replace("\r\n", "\n").Split('\n').ToList();
        int start = lines.FindIndex(l => l.Trim().Equals($"[{section}]", StringComparison.OrdinalIgnoreCase));
        if (start < 0)
        {
            if (lines.Count > 0 && lines[^1].Length != 0) lines.Add("");
            lines.Add($"[{section}]");
            lines.Add($"{key}={value}");
            return string.Join("\r\n", lines);
        }
        int end = lines.FindIndex(start + 1, l => l.TrimStart().StartsWith('['));
        if (end < 0) end = lines.Count;
        for (int i = start + 1; i < end; i++)
        {
            var t = lines[i].TrimStart();
            if (t.StartsWith(';')) continue;
            int eq = t.IndexOf('=');
            if (eq > 0 && t[..eq].Trim().Equals(key, StringComparison.OrdinalIgnoreCase))
            {
                lines[i] = $"{key}={value}";
                return string.Join("\r\n", lines);
            }
        }
        // Not there: right after the last non-empty line of the section.
        int at = end;
        while (at > start + 1 && lines[at - 1].Trim().Length == 0) at--;
        lines.Insert(at, $"{key}={value}");
        return string.Join("\r\n", lines);
    }

    /// <summary>The value of key in [section], or null (commented-out keys don't count).</summary>
    public static string? Get(string text, string section, string key)
    {
        string? current = null;
        foreach (var raw in text.Replace("\r\n", "\n").Split('\n'))
        {
            var t = raw.Trim();
            if (t.StartsWith('[') && t.EndsWith(']')) { current = t[1..^1].Trim(); continue; }
            if (t.Length == 0 || t.StartsWith(';') || t.StartsWith('#') || current == null) continue;
            int eq = t.IndexOf('=');
            if (eq > 0 && current.Equals(section, StringComparison.OrdinalIgnoreCase)
                && t[..eq].Trim().Equals(key, StringComparison.OrdinalIgnoreCase))
                return t[(eq + 1)..].Trim();
        }
        return null;
    }

    /// <summary>Every (section, key, value) of an ini, in order (commented-out keys skipped).</summary>
    public static IEnumerable<(string Section, string Key, string Value)> Entries(string text)
    {
        string? current = null;
        foreach (var raw in text.Replace("\r\n", "\n").Split('\n'))
        {
            var t = raw.Trim();
            if (t.StartsWith('[') && t.EndsWith(']')) { current = t[1..^1].Trim(); continue; }
            if (t.Length == 0 || t.StartsWith(';') || t.StartsWith('#') || current == null) continue;
            int eq = t.IndexOf('=');
            if (eq > 0) yield return (current, t[..eq].Trim(), t[(eq + 1)..].Trim());
        }
    }

    // The player's own choices in CrimsonTogether.ini that a Start must not reset to the template's value.
    // Everything else follows the template, so a new mod version's defaults (fixes) still reach everyone.
    // Never a key the launcher writes itself: the old file would undo what was just picked in the window.
    public static readonly (string Section, string Key)[] Kept =
    [
        ("net", "ban_list"),
        ("overlay", "enabled"),
        ("overlay", "self_marker"),
        ("coop", "save_backup"),
    ];

    /// <summary>
    /// The ini a Start writes: <paramref name="built"/> (template + the launcher's choices), with the
    /// <see cref="Kept"/> keys of the old CrimsonTogether.ini, then every key of CrimsonTogether.user.ini on top (the place for
    /// your own settings: the launcher never writes it). Keys the launcher sets (name, role, relay, room)
    /// can't be overridden from CrimsonTogether.user.ini: the launcher's window decides those.
    /// </summary>
    public static string Merge(string built, string? oldIni, string? userIni)
    {
        if (oldIni != null)
            foreach (var (section, key) in Kept)
                if (Get(oldIni, section, key) is { } v) built = Set(built, section, key, v);
        if (userIni != null)
            foreach (var (section, key, value) in Entries(userIni))
                if (!LauncherOwned(section, key)) built = Set(built, section, key, value);
        return built;
    }

    private static bool LauncherOwned(string section, string key) => (section.ToLowerInvariant(), key.ToLowerInvariant()) switch
    {
        ("general", "player_name") or ("net", "transport") or ("net", "role") or ("relay", "server") or ("relay", "room")
            // A friend's progress in this player's save, and two untried features: only the boxes they see decide.
            or ("coop", "share_story") or ("coop", "suppress_people") or ("coop", "show_pet") => true,
        ("coop", "share_voice") or ("coop", "ride_fix") or ("coop", "finish_push")
            or ("coop", "guest_hit_collision") or ("coop", "show_bag") => true,
        _ => false,
    };

    /// <summary>Only what the mod reads in a name: printable ASCII, no '=' or newlines, 24 characters.</summary>
    public static string CleanName(string name)
    {
        var s = new string(name.Where(c => c >= 0x20 && c < 0x7F && c != '=' && c != ';').ToArray()).Trim();
        // 12-12: a folder path pasted as the name ("Q:\Steam\steamapps\commo") went to the other player.
        if (s.IndexOfAny(['\\', '/', ':']) >= 0) s = "";
        if (s.Length > 24) s = s[..24];
        return s.Length == 0 ? "Player" : s;
    }

    /// <summary>The full CrimsonTogether.ini for a host or a guest joining through the relay.</summary>
    public static string Build(bool host, string name, string relay, string code)
    {
        var text = Mod.Template(host);
        text = Set(text, "general", "player_name", CleanName(name));
        text = Set(text, "net", "transport", "relay");
        text = Set(text, "net", "role", host ? "host" : "guest");
        text = Set(text, "relay", "server", relay);
        text = Set(text, "relay", "room", RoomCode.Format(code));
        text = Set(text, "overlay", "language", L.Current == "es" ? "es" : "en");  // the mod's panel has these two
        return text;
    }
}

/// <summary>What the launcher remembers, in %APPDATA%\CrimsonTogether\launcher.json.</summary>
internal sealed class Settings
{
    public string Name { get; set; } = Environment.UserName;
    public string? GameDir { get; set; }
    /// <summary>The player picked GameDir; false = the launcher found it.</summary>
    public bool GameDirChosen { get; set; }
    public string? HostCode { get; set; }
    public string? JoinCode { get; set; }
    /// <summary>The address of that friend's PC, from the same invite: "26.1.2.3".</summary>
    public string? JoinAddress { get; set; }
    /// <summary>The role now, and last time's when the launcher opens.</summary>
    public bool Host { get; set; } = true;
    /// <summary>The last friend met in the lobby ("" = nobody yet, or a new friend's code since then).</summary>
    public string FriendName { get; set; } = "";
    /// <summary>That friend has used HostCode as it is now, and SentAddress with it.</summary>
    public bool FriendHasCode { get; set; }
    public string? SentAddress { get; set; }
    /// <summary>The player knows what to answer when Windows' firewall asks.</summary>
    public bool ToldFirewall { get; set; }
    /// <summary>On by default: friends on Discord see "Crimson Together" (Discord.cs).</summary>
    public bool ShowOnDiscord { get; set; } = true;
    /// <summary>"" = Windows' language when the launcher has it (en, es, ko), else English.</summary>
    public string Language { get; set; } = "";
    // Co-op settings (CoopSettings.cs, launcher 0.6.13): the mod's defaults.
    public bool Voice { get; set; } = true;
    public int VoiceKey { get; set; } = 0x05;  // Mouse 4
    public bool PartnerRevive { get; set; } = true;
    public bool NoMenuPause { get; set; } = true;
    public string EnemyHpScale { get; set; } = "1.5";
    /// <summary>[coop] horse, on by default. A name of its own in the file: "HorseCopy": false there is the default from when it was a test.</summary>
    [JsonPropertyName("ShowHorse")]
    public bool HorseCopy { get; set; } = true;
    /// <summary>Off by default: [coop] share_story (quests and boss fights count for both players, src/common/share_gate.h).</summary>
    public bool ShareStory { get; set; }
    /// <summary>On by default, never tried in the game: [coop] suppress_people (only the one who joins). A name of its own in the file:
    /// "Villagers": false there is the default up to 0.7.0, so the update turns it on once and a choice made since is kept.</summary>
    [JsonPropertyName("HostVillagers")]
    public bool Villagers { get; set; } = true;
    /// <summary>Off by default, never tried in the game: [coop] show_pet (both).</summary>
    public bool ShowPet { get; set; }
    /// <summary>The 0.7 trials, never tried in the game. On, so that testing them takes no file and no click:
    /// [coop] share_voice, and ride_fix, finish_push, guest_hit_collision, show_bag.</summary>
    public bool Voices { get; set; } = true;
    /// <summary>Off by default, never run in the game and could close it: [coop] share_mouth (needs share_voice).</summary>
    public bool Mouth { get; set; }
    public bool Trials { get; set; } = true;

    /// <summary>The tests point this at a folder of their own.</summary>
    internal static string FilePath =
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "CrimsonTogether", "launcher.json");

    public static Settings Load()
    {
        for (int tries = 0; ; tries++)
        {
            // A "Name": null in a damaged file counts as damaged too: nothing here expects it.
            try { return JsonSerializer.Deserialize<Settings>(File.ReadAllText(FilePath), new JsonSerializerOptions { RespectNullableAnnotations = true }) ?? new Settings(); }
            // A virus scanner or a second launcher has it for a moment. Starting anew would write over the code the friend already has.
            catch (IOException) when (File.Exists(FilePath) && tries < 40) { Thread.Sleep(50); }
            catch { return new Settings(); }
        }
    }

    public void Save()
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
            // In one step: a crash while writing would cost the code the friend already has.
            File.WriteAllText(FilePath + ".new", JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
            if (File.Exists(FilePath)) File.Replace(FilePath + ".new", FilePath, null);
            else File.Move(FilePath + ".new", FilePath);
        }
        catch { }
    }
}
