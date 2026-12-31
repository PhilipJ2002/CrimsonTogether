// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
namespace Cdmp.Launcher;

internal enum GameRun { Closed, Starting, Running }

/// <summary>What one launcher tells the other while both are in the lobby (Lobby.cs sends it, LobbyChecks.cs compares it).</summary>
/// <param name="ModId">The first 16 hex digits of the SHA-256 of the CrimsonTogether.asi that Start installs: two private builds can carry the same version number.</param>
/// <param name="GameBuild">The PE timestamp of CrimsonDesert.exe; 0 = game not found.</param>
/// <param name="PingMs">From one PC to the other and back, as the guest's launcher measures it (the relay is on the host's PC); null = no answer yet.</param>
/// <param name="EnemyHpScale">"1", "1.5" or "2", as in [coop] enemy_hp_scale.</param>
internal sealed record LobbyInfo(
    string Name, string LauncherVersion, string ModVersion, string ModId, uint GameBuild, int? PingMs,
    bool ShareStory, string EnemyHpScale, bool Voice, bool Ready, GameRun Game);
