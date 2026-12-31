"""The Blaze servers' table of which part of the world an IPv4 address is in.

Two players play peer hosted only when both are outside North America (Blaze's
PeerOnlyOutsideNorthAmerica, documentation/servers/blaze.md). The servers look the players'
addresses up in this file, which is built into them: no address is sent anywhere.

    python tools/content/ip_regions.py                   download the newest data, write the table
    python tools/content/ip_regions.py --csv FILE        the same from a file already downloaded
    python tools/content/ip_regions.py --look 8.8.8.8    what the table says of an address

Data: "user-country" of https://github.com/sapics/ip-location-db (made daily from the
registries' and the networks' own published files), Public Domain Dedication and License 1.0:
free to redistribute, no attribution needed. The download is checked against its published SHA-256.

The table is text: a line per run of addresses, its first address in hex and its region, up to
the next line. NA North America (Central America, the Caribbean, Bermuda and Greenland too: their
way to the server is through the United States), EU, AS, AF, SA, OC; - not known. Private, loopback,
carrier-grade NAT and other addresses that are nobody's place are always "-".
"""
import argparse
import bisect
import datetime
import hashlib
import ipaddress
import pathlib
import urllib.request

RELEASES = "https://github.com/sapics/ip-location-db/releases/download"
NAME = "user-country-ipv4.csv"
TABLE = pathlib.Path(__file__).resolve().parents[2] / "online/rust/crates/blazeserver/data/ip-regions.txt"

COUNTRIES = {
    "NA": "US CA MX GL PM BM UM BZ CR GT HN NI PA SV AG AI AW BB BL BQ BS CU CW DM DO GD GP HT JM KN KY LC MF MQ MS PR "
          "SX TC TT VC VG VI",
    "SA": "AR BO BR CL CO EC FK GF GY PE PY SR UY VE",
    "EU": "AD AL AT AX BA BE BG BY CH CY CZ DE DK EE ES FI FO FR GB GG GI GR HR HU IE IM IS IT JE LI LT LU LV MC MD ME "
          "MK MT NL NO PL PT RO RS RU SE SI SJ SK SM UA VA XK",
    "AS": "AE AF AM AZ BD BH BN BT CN GE HK ID IL IN IO IQ IR JO JP KG KH KP KR KW KZ LA LB LK MM MN MO MV MY NP OM PH "
          "PK PS QA SA SG SY TH TJ TL TM TR TW UZ VN YE",
    "AF": "AO BF BI BJ BW CD CF CG CI CM CV DJ DZ EG EH ER ET GA GH GM GN GQ GW KE KM LR LS LY MA MG ML MR MU MW MZ NA "
          "NE NG RE RW SC SD SH SL SN SO SS ST SZ TD TG TN TZ UG YT ZA ZM ZW",
    "OC": "AS AU CC CK CX FJ FM GU KI MH MP NC NF NR NU NZ PF PG PN PW SB TK TO TV VU WF WS",
}
REGION = {c: region for region, names in COUNTRIES.items() for c in names.split()}

# Not a place, whatever the data says of them (RFC 6890).
NOWHERE = [ipaddress.ip_network(n) for n in (
    "0.0.0.0/8", "10.0.0.0/8", "100.64.0.0/10", "127.0.0.0/8", "169.254.0.0/16", "172.16.0.0/12", "192.0.0.0/24",
    "192.0.2.0/24", "192.168.0.0/16", "198.18.0.0/15", "198.51.100.0/24", "203.0.113.0/24", "224.0.0.0/3")]


def number(address):
    return int(ipaddress.IPv4Address(address))


def runs(csv):
    """[(first address, region)]: each run up to the next, neighbours of one region joined."""
    edges = {0: "-"}
    end = -1
    for line in csv.splitlines():
        first, last, country = line.strip().split(",")
        first, last = number(first), number(last)
        if first <= end or last < first:
            raise SystemExit(f"the data is not in order at {line!r}")
        edges[first] = REGION.get(country, "-")
        edges[last + 1] = "-"
        end = last
    for net in NOWHERE:
        first, after = int(net.network_address), int(net.broadcast_address) + 1
        starts = sorted(edges)
        then = edges[starts[bisect.bisect_right(starts, after) - 1]]
        for start in starts:
            if first <= start < after:
                del edges[start]
        edges[first], edges[after] = "-", then
    edges.pop(1 << 32, None)
    out = []
    for start in sorted(edges):
        if not out or out[-1][1] != edges[start]:
            out.append((start, edges[start]))
    return out


def fetch(path):
    with urllib.request.urlopen(f"{RELEASES}/{path}", timeout=120) as r:
        return r.read()


def look(address):
    table = [line.split() for line in TABLE.read_text("ascii").splitlines() if not line.startswith("#")]
    return table[bisect.bisect_right([int(start, 16) for start, _ in table], number(address)) - 1][1]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--csv", type=pathlib.Path, help="a downloaded " + NAME)
    ap.add_argument("--look", metavar="ADDRESS")
    args = ap.parse_args()
    if args.look:
        print(look(args.look))
        return
    data = args.csv.read_bytes() if args.csv else fetch(f"latest/{NAME}")
    digest = hashlib.sha256(data).hexdigest()
    if not args.csv and digest != (published := fetch(f"checksum/{NAME}.sha256").decode().split()[0]):
        raise SystemExit(f"the download is damaged: SHA-256 {digest}, published {published}")
    table = runs(data.decode("ascii"))
    if len(table) < 10000:
        raise SystemExit(f"only {len(table)} runs: not the whole data")
    today = datetime.date.today().isoformat()
    text = (f"# {today}: made by tools/content/ip_regions.py from {NAME}\n"
            f"# (github.com/sapics/ip-location-db, PDDL 1.0), SHA-256 {digest}\n"
            + "".join(f"{start:08x} {region}\n" for start, region in table))
    TABLE.parent.mkdir(parents=True, exist_ok=True)
    TABLE.write_text(text, "ascii", newline="\n")
    print(f"{TABLE}: {len(table)} runs, {len(text) // 1024} KB")


if __name__ == "__main__":
    main()
