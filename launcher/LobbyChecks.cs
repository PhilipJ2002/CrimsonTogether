// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
namespace Cdmp.Launcher;

internal enum CheckKind { Mod, Game, Connection, Quests, Enemies, Voice }

internal enum Actor { Nobody, Me, Friend }

/// <summary>The button of a check on this PC. The labels are the window's.</summary>
internal enum CheckAction { None, ShowLauncherFile, OpenSteam, PickGameFolder, TurnMySharingOff, TurnMySharingOn, SendMyToughness, UseTheirToughness, TurnMyVoiceOff, TurnMyVoiceOn }

/// <summary>A check as a coin with two halves, the left one mine: Full = both the same, Half = only mine is good (or nobody is here yet), None = mine is not, Bad = no start.</summary>
internal enum Coin { Half, None, Full, Bad }

/// <param name="Short">A few words under the coin: "0.6.0", "Not the same". LobbyChecks.ForBoth has the longer ones for Ready.</param>
/// <param name="Text">What is wrong and who does what; "" when there is nothing to say. With a Title it goes on from there.</param>
/// <param name="Who">Who has to act. Nobody: only good to know, or nothing can be done in the launcher.</param>
/// <param name="Blocks">The two games would never meet: no start while this is so.</param>
internal sealed record LobbyCheck(CheckKind Kind, bool Fine, string Short, string Text = "",
    Actor Who = Actor.Nobody, CheckAction Action = CheckAction.None, bool Blocks = false)
{
    public Coin Coin { get; init; }
    /// <summary>The heading over Text where the check has a row of its own (what blocks, and quests); "" = it has none.</summary>
    public string Title { get; init; } = "";
    /// <summary>Title speaks of the friend's PC.</summary>
    public bool Theirs { get; init; }
}

/// <summary>A friend's name in a sentence, a title or on a button: one of up to 12 letters. A longer one stands only under the medallion.</summary>
internal static class Names
{
    public static string? Short(string name) => name.Length is > 0 and <= 12 ? name : null;
    public static string Friend(string name) => Short(name) ?? L.T("your friend");
    /// <summary>At the start of a sentence.</summary>
    public static string FriendFirst(string name) => Short(name) is { } s ? char.ToUpperInvariant(s[0]) + s[1..] : L.T("Your friend");
}

/// <summary>Compares what the two launchers told each other. Both sides get answers that fit together.</summary>
internal static class LobbyChecks
{
    /// <summary>A round trip to the relay up to this many ms counts as a good connection.</summary>
    public const int GoodPingMs = 150;

    /// <summary>The six checks as this PC sees them, always in the order of CheckKind; friend null = my half only.</summary>
    public static LobbyCheck[] Compare(LobbyInfo me, LobbyInfo? friend, bool iHost)
    {
        LobbyCheck[] all = [Mods(me, friend, iHost), Games(me, friend), Connections(me, friend), Quests(me, friend), Enemies(me, friend, iHost), Voices(me, friend)];
        return [.. all.Select(c => c with { Coin = CoinOf(c, me, friend) })];
    }

    private static Coin CoinOf(LobbyCheck c, LobbyInfo me, LobbyInfo? friend)
    {
        if (c.Blocks) return Coin.Bad;
        if (c.Fine && friend != null) return Coin.Full;
        bool mine = c.Kind switch
        {
            CheckKind.Connection => me.PingMs <= GoodPingMs,
            CheckKind.Quests => friend == null || me.ShareStory,
            CheckKind.Voice => friend == null || me.Voice,
            _ => true,
        };
        return mine ? Coin.Half : Coin.None;
    }

    /// <summary>The words on Ready: "0.6.0 on both PCs", "Good for both", and still "Only you" where the two differ without stopping the start.</summary>
    public static string ForBoth(LobbyCheck c) => c.Kind switch
    {
        _ when !c.Fine => c.Short,
        CheckKind.Quests => c.Short,
        CheckKind.Mod or CheckKind.Game => L.F("{0} on both PCs", c.Short),
        _ => L.F("{0} for both", c.Short),
    };

    private static LobbyCheck Mods(LobbyInfo me, LobbyInfo? friend, bool iHost)
    {
        if (friend == null) return new(CheckKind.Mod, true, me.ModVersion);
        if (me.ModId == friend.ModId) return new(CheckKind.Mod, true, me.ModVersion);
        // The mod comes with the launcher, so the one with the newer mod hands over their launcher.
        Version.TryParse(me.ModVersion, out var mine);
        Version.TryParse(friend.ModVersion, out var theirs);
        bool sameNumber = Equals(mine, theirs), iSend = sameNumber ? iHost : Mod.IsNewer(mine, theirs);
        var (title, text) = (sameNumber, iSend) switch
        {
            (false, true) => (L.T("{0} has an older mod."), L.T("Send {1} your launcher file, for example on Discord.\nThis check turns good when {1} opens it.")),
            (false, false) => (L.T("{0} has a newer mod."), L.T("Ask {1} for the launcher file.\nThen close this launcher and open the new one.")),
            (true, true) => (L.T("{0}'s mod is another build."), L.T("Both say {2}, but they are not the same. Send {1} your launcher file.")),
            (true, false) => (L.T("{0}'s mod is another build."), L.T("Both say {2}, but they are not the same. Ask {1} for the launcher file.")),
        };
        string Say(string s) => string.Format(s, Names.FriendFirst(friend.Name), Names.Friend(friend.Name), me.ModVersion);
        return new(CheckKind.Mod, false, L.T("Not the same"), Say(text), iSend ? Actor.Me : Actor.Friend,
                   iSend ? CheckAction.ShowLauncherFile : CheckAction.None, Blocks: true) { Title = Say(title), Theirs = true };
    }

    private static LobbyCheck Games(LobbyInfo me, LobbyInfo? friend)
    {
        static LobbyCheck Bad(string brief, string title, string text, Actor who = Actor.Nobody, bool theirs = false, CheckAction action = CheckAction.None) =>
            new(CheckKind.Game, false, brief, text, who, action, Blocks: true) { Title = title, Theirs = theirs };
        var first = friend == null ? "" : Names.FriendFirst(friend.Name);

        if (me.GameBuild == 0) return Bad(L.T("Not found"), L.T("Your game was not found."), L.T("Pick its folder under This PC."), Actor.Me, action: CheckAction.PickGameFolder);
        if (friend == null)
            return me.GameBuild == Game.SupportedPeTimestamp ? new(CheckKind.Game, true, Game.SupportedBuild)
                 : me.GameBuild < Game.SupportedPeTimestamp ? Bad(L.T("Too old"), L.T("Your game is too old for the mod."), L.T("Let Steam update Crimson Desert."), Actor.Me, action: CheckAction.OpenSteam)
                 : Bad(L.T("Too new"), L.T("Your game is newer than the mod."), L.T("You need a new launcher file."));
        if (friend.GameBuild == 0) return Bad(L.T("Not found"), L.F("{0}'s game was not found.", first), L.F("{0} picks its folder under This PC.", first), Actor.Friend, theirs: true);

        // With the same mod on both PCs we know which game both need. With two mods the check above comes first.
        bool sameMod = me.ModId == friend.ModId;
        if (sameMod && Math.Max(me.GameBuild, friend.GameBuild) > Game.SupportedPeTimestamp)
            return Bad(L.T("Too new"), me.GameBuild == friend.GameBuild ? L.T("Your games are newer than the mod.")
                : me.GameBuild > friend.GameBuild ? L.T("Your game is newer than the mod.")
                : L.F("{0}'s game is newer than the mod.", first), L.T("You both need a new launcher file."), theirs: me.GameBuild < friend.GameBuild);
        if (me.GameBuild == friend.GameBuild)
            return me.GameBuild == Game.SupportedPeTimestamp ? new(CheckKind.Game, true, Game.SupportedBuild)
                 : sameMod ? Bad(L.T("Too old"), L.T("Both games are too old for the mod."), L.T("Let Steam update Crimson Desert on both PCs."), Actor.Me, action: CheckAction.OpenSteam)
                 : new(CheckKind.Game, true, L.T("The same"));
        return me.GameBuild < friend.GameBuild
            ? Bad(L.T("Not the same"), L.T("Your game is older."), L.F("Let Steam update Crimson Desert, then come back here. {0} waits in the lobby.", first), Actor.Me, action: CheckAction.OpenSteam)
            : Bad(L.T("Not the same"), L.F("{0}'s game is older.", first), L.T("Steam has to update it on that PC. You have nothing to do."), Actor.Friend, theirs: true);
    }

    private static LobbyCheck Connections(LobbyInfo me, LobbyInfo? friend)
    {
        if (me.PingMs is not { } mine || (friend != null && friend.PingMs == null)) return new(CheckKind.Connection, false, L.T("Checking"));
        if (mine > GoodPingMs)
            return new(CheckKind.Connection, false, L.T("Slow for you"), L.F("Your connection is slow ({0} ms). You will see each other late.", mine));
        if (friend?.PingMs is > GoodPingMs)
            return new(CheckKind.Connection, false, L.F("Slow for {0}", Names.Friend(friend.Name)),
                       L.F("{0}'s connection is slow ({1} ms). You will see each other late.", Names.FriendFirst(friend.Name), friend.PingMs));
        return new(CheckKind.Connection, true, L.T("Good"));
    }

    private static LobbyCheck Quests(LobbyInfo me, LobbyInfo? friend)
    {
        if (friend == null || me.ShareStory == friend.ShareStory)
            return new(CheckKind.Quests, true, L.T(!me.ShareStory ? "Not shared" : friend == null ? "Only you" : "Shared"));
        // Either of them can settle it, so each is offered their own switch.
        return me.ShareStory
            ? new(CheckKind.Quests, false, L.T("Only you"), L.F("Nothing is shared until {0} turns it on too.", Names.Friend(friend.Name)),
                  Actor.Me, CheckAction.TurnMySharingOff) { Title = L.T("Only you share quests.") }
            : new(CheckKind.Quests, false, L.F("Only {0}", Names.Friend(friend.Name)), L.T("Nothing is shared until you turn it on too."),
                  Actor.Me, CheckAction.TurnMySharingOn) { Title = L.F("Only {0} shares quests.", Names.Friend(friend.Name)) };
    }

    private static LobbyCheck Enemies(LobbyInfo me, LobbyInfo? friend, bool iHost)
    {
        var mine = Brief(me.EnemyHpScale);
        if (friend == null || me.EnemyHpScale == friend.EnemyHpScale) return new(CheckKind.Enemies, true, mine);
        var theirs = Brief(friend.EnemyHpScale);
        return new(CheckKind.Enemies, false, L.F("You: {0}", mine),
                   iHost ? L.F("Your enemies are {0}, {1} has {2}.", mine, Names.Friend(friend.Name), theirs)
                         : L.F("{0} has {1} enemies, you have {2}.", Names.FriendFirst(friend.Name), theirs, mine),
                   Actor.Me, iHost ? CheckAction.SendMyToughness : CheckAction.UseTheirToughness);
    }

    // "Tougher x1.5" without its number: there is little room under a coin.
    private static string Brief(string toughness) => CoopSettings.ToughnessName(toughness).Split(" x")[0];

    private static LobbyCheck Voices(LobbyInfo me, LobbyInfo? friend)
    {
        if (friend == null || me.Voice == friend.Voice) return new(CheckKind.Voice, true, L.T(me.Voice ? "On" : "Off"));
        return me.Voice
            ? new(CheckKind.Voice, false, L.T("Only you"), L.T("Only you have voice chat on. It works when both turn it on."), Actor.Me, CheckAction.TurnMyVoiceOff)
            : new(CheckKind.Voice, false, L.F("Only {0}", Names.Friend(friend.Name)), L.F("{0} has voice chat on, you have it off.", Names.FriendFirst(friend.Name)), Actor.Me, CheckAction.TurnMyVoiceOn);
    }
}
