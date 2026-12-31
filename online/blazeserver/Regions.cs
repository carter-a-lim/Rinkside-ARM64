using System.Globalization;
using System.Net;
using System.Net.Sockets;
using NLog;

namespace Zamboni3;

// Which part of the world a player is in, from the address its game signed in from. The table
// (online/rust/crates/blazeserver/data/ip-regions.txt, made by tools/content/ip_regions.py) is built in: no
// address leaves this server. Private, loopback, IPv6 and unlisted addresses are not known.
public static class Regions
{
    public const string Unknown = "?";

    private static readonly Logger Logger = LogManager.GetCurrentClassLogger();
    // Where each run of addresses starts, and its region up to the next one.
    private static readonly Lazy<(uint[] Starts, string[] Names)> Table = new(Load);

    // NA (with Central America and the Caribbean), EU, AS, AF, SA, OC or Unknown.
    public static string Of(ServerPlayer player)
    {
        IPAddress ip;
        try
        {
            ip = (player.BlazeServerConnection.ProtoFireConnection.Socket.RemoteEndPoint as IPEndPoint)?.Address;
        }
        catch (Exception e) when (e is ObjectDisposedException or SocketException)
        {
            return Unknown; // the player just left
        }
        if (ip is { IsIPv4MappedToIPv6: true }) ip = ip.MapToIPv4();
        if (ip is not { AddressFamily: AddressFamily.InterNetwork }) return Unknown;
        var b = ip.GetAddressBytes();
        var at = Array.BinarySearch(Table.Value.Starts, (uint)(b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3]));
        if (at < 0) at = ~at - 1;
        return at < 0 ? Unknown : Table.Value.Names[at];
    }

    // Known, and not North America.
    public static bool OutsideNorthAmerica(string region) => region != Unknown && region != "NA";

    // IpRegionsFile in place of the built-in table. A file that can't be read leaves every region
    // unknown: those games then play on the game server.
    private static (uint[], string[]) Load()
    {
        var file = Program.ZamboniConfig.IpRegionsFile;
        try
        {
            using var reader = string.IsNullOrEmpty(file)
                ? new StreamReader(typeof(Regions).Assembly.GetManifestResourceStream("ip-regions.txt")!)
                : new StreamReader(file);
            var starts = new List<uint>();
            var names = new List<string>();
            for (var n = 1; reader.ReadLine() is { } line; n++)
            {
                if (line == "" || line[0] == '#') continue;
                var parts = line.Split(' ');
                if (parts.Length != 2 || !uint.TryParse(parts[0], NumberStyles.AllowHexSpecifier, CultureInfo.InvariantCulture, out var start) ||
                    starts.Count > 0 && starts[^1] >= start || parts[1] is not ("-" or "NA" or "EU" or "AS" or "AF" or "SA" or "OC"))
                    throw new FormatException($"line {n}: \"{line}\"");
                starts.Add(start);
                names.Add(parts[1] == "-" ? Unknown : string.Intern(parts[1]));
            }
            if (starts.Count == 0) throw new FormatException("empty");
            return (starts.ToArray(), names.ToArray());
        }
        catch (Exception e)
        {
            Logger.Error($"IP region table \"{file}\": {e.Message}: no player's region is known");
            return (Array.Empty<uint>(), Array.Empty<string>());
        }
    }
}
