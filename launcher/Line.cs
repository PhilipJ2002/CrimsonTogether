// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace Cdmp.Launcher;

/// <summary>In the order in which they are taken: a VPN reaches the friend wherever they are, the home network only at home.</summary>
internal enum LineKind { Radmin, Tailscale, Hamachi, ZeroTier, Home }

/// <summary>A network of this PC that the friend may be in too, and this PC's address there.</summary>
internal sealed partial record Line(LineKind Kind, IPAddress Address, int Prefix)
{
    private static readonly IPNetwork Radmin = IPNetwork.Parse("26.0.0.0/8"), Tailscale = IPNetwork.Parse("100.64.0.0/10"), Hamachi = IPNetwork.Parse("25.0.0.0/8");
    private static readonly IPNetwork[] Private = [IPNetwork.Parse("10.0.0.0/8"), IPNetwork.Parse("172.16.0.0/12"), IPNetwork.Parse("192.168.0.0/16")];

    public string Name => Kind switch
    {
        LineKind.Radmin => "Radmin VPN", LineKind.Tailscale => "Tailscale", LineKind.Hamachi => "Hamachi", LineKind.ZeroTier => "ZeroTier",
        _ => L.T("Home network"),
    };

    /// <summary>Those of this PC, the best first.</summary>
    public static IReadOnlyList<Line> All()
    {
        var all = new List<Line>();
        bool radminOff = RadminOff();
        try
        {
            foreach (var card in NetworkInterface.GetAllNetworkInterfaces().Where(c => c.OperationalStatus == OperationalStatus.Up))
            {
                var ip = card.GetIPProperties();
                bool gateway = ip.GatewayAddresses.Any(g => g.Address.AddressFamily == AddressFamily.InterNetwork && !g.Address.Equals(IPAddress.Any));
                foreach (var a in ip.UnicastAddresses.Where(a => a.Address.AddressFamily == AddressFamily.InterNetwork))
                    if (Of($"{card.Name} {card.Description}", gateway, a.Address, a.PrefixLength, radminOff) is { } line) all.Add(line);
            }
        }
        catch (NetworkInformationException) { }  // a card pulled out while we look: the next look comes soon
        return [.. all.OrderBy(l => l.Kind)];
    }

    /// <summary>What a network card is good for; null = nobody else is behind it. A VPN counts by name and by address: others use these addresses too.</summary>
    internal static Line? Of(string card, bool gateway, IPAddress address, int prefix, bool radminOff = false)
    {
        bool Named(string name) => card.Contains(name, StringComparison.OrdinalIgnoreCase);
        bool home = Private.Any(n => n.Contains(address));
        LineKind? kind = Radmin.Contains(address) && Named("Radmin") && !radminOff ? LineKind.Radmin
            : Tailscale.Contains(address) && Named("Tailscale") ? LineKind.Tailscale
            : Hamachi.Contains(address) && Named("Hamachi") ? LineKind.Hamachi
            : home && Named("ZeroTier") ? LineKind.ZeroTier
            : home && gateway ? LineKind.Home : null;  // without a gateway: a virtual machine's, or another program's
        return kind is { } k ? new(k, address, prefix) : null;
    }

    /// <summary>Radmin VPN keeps its network card up while it is switched off; only its own switch says which. Not there = on.</summary>
    public static bool RadminOff() => Registry.GetValue(@"HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\Famatech\RadminVPN\1.0", "PowerOn", null) is 0;

    /// <summary>The VPN an address belongs to; null = a private one, as at home and in ZeroTier.</summary>
    public static string? VpnOf(string address) => IPAddress.Parse(address) is var a && Radmin.Contains(a) ? "Radmin VPN" : Tailscale.Contains(a) ? "Tailscale" : Hamachi.Contains(a) ? "Hamachi" : null;

    /// <summary>The friend's address lies in this network. Nothing is sent to one that does not: 26.x and 25.x belong to strangers on the internet.</summary>
    public bool Reaches(string address) => VpnOf(address) is { } vpn ? vpn == Name
        : Prefix > 0 && (Bits(IPAddress.Parse(address)) ^ Bits(Address)) >> (32 - Prefix) == 0;

    private static uint Bits(IPAddress a) => System.Buffers.Binary.BinaryPrimitives.ReadUInt32BigEndian(a.GetAddressBytes());

    /// <summary>The address in an invite, or null.</summary>
    public static string? Find(string? text) => Address4().Matches(RoomCode.Newest(text ?? "")).Select(m => m.Value).FirstOrDefault(OfFriend);

    /// <summary>One that a friend's PC can have in a shared network, never one on the internet or this PC itself.</summary>
    internal static bool OfFriend(string address) =>
        IPAddress.TryParse(address, out var a) && a.ToString() == address && (Radmin.Contains(a) || Tailscale.Contains(a) || Hamachi.Contains(a) || Private.Any(n => n.Contains(a)));

    [GeneratedRegex(@"(?<![\w.])\d{1,3}(?:\.\d{1,3}){3}(?!\.?\w)")]
    private static partial Regex Address4();
}
