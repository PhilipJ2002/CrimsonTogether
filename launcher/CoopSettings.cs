// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
namespace Cdmp.Launcher;

/// <summary>
/// "Co-op settings": the choices the window offers, what it has to say about them, and how they get into CrimsonTogether.ini on
/// every Start. The choices themselves are in Settings. CrimsonTogether.user.ini still overrides them, except share_story,
/// suppress_people and show_pet (Ini.LauncherOwned).
/// </summary>
internal static class CoopSettings
{
    // Push-to-talk keys offered (virtual-key code, label for L.T).
    public static readonly (int Vk, string Name)[] VoiceKeys =
    [
        (0x05, "Mouse 4"),
        (0x06, "Mouse 5"),
        (0x14, "Caps Lock"),
        (0x56, "V"),
        (0x42, "B"),
        (0x5A, "Z"),
    ];
    // Enemy toughness offered (enemy_hp_scale, label for L.T).
    public static readonly (string Value, string Name)[] Toughness =
    [
        ("1", "Normal"),
        ("1.5", "Tougher x1.5"),
        ("2", "Much tougher x2"),
    ];

    /// <summary>The label of a toughness in the player's language.</summary>
    public static string ToughnessName(string value) =>
        Toughness.Where(t => t.Value == value).Select(t => L.T(t.Name)).FirstOrDefault("?");

    /// <summary>The choices into the ini text a Start writes (before CrimsonTogether.user.ini is merged on top).</summary>
    public static string Apply(string ini, Settings s)
    {
        ini = Ini.Set(ini, "voice", "enabled", s.Voice ? "1" : "0");
        ini = Ini.Set(ini, "voice", "ptt_key", s.VoiceKey.ToString());
        ini = Ini.Set(ini, "coop", "partner_revive", s.PartnerRevive ? "1" : "0");
        ini = Ini.Set(ini, "coop", "no_menu_pause", s.NoMenuPause ? "1" : "0");
        ini = Ini.Set(ini, "coop", "horse", s.HorseCopy ? "1" : "0");
        ini = Ini.Set(ini, "coop", "share_story", s.ShareStory ? "1" : "0");
        ini = Ini.Set(ini, "coop", "suppress_people", s.Villagers ? "1" : "0");
        ini = Ini.Set(ini, "coop", "show_pet", s.ShowPet ? "1" : "0");
        ini = Ini.Set(ini, "coop", "enemy_hp_scale", s.EnemyHpScale);
        ini = Ini.Set(ini, "coop", "share_voice", s.Voices ? "1" : "0");
        ini = Ini.Set(ini, "coop", "share_mouth", s.Mouth ? "1" : "0");
        foreach (var trial in new[] { "ride_fix", "finish_push", "guest_hit_collision", "show_bag" })
            ini = Ini.Set(ini, "coop", trial, s.Trials ? "1" : "0");
        return ini;
    }
}
