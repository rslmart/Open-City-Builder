#!/usr/bin/env python3
"""OCB-D2 small-city generator (cities A "Rail", later B and C): scripts for the 128 medium tile of region "OCB B2 N", tile 3,3.

  d2gen.py city OUTDIR EXEMPLARS.json [--variant A] [--no-freight-station] [options]
                                            OUTDIR/{build.txt, grow.txt, layout.json, roadtest.txt}   (--no-freight-station: build_control.txt only)
  d2gen.py probe OUT.txt EXEMPLARS.json     rprobe.txt: the rail / light-rail / monorail / station probe for an empty 128 tile
  d2gen.py check EXEMPLARS.json MODS.conf SCRIPT... [--growth]    b2gen.py check (the mods / cheat check; exit 1 on a finding)

Reuses b2gen.py (the district and quarter geometry, drag ordering, OPEN, check) and the catalogue of b2exemplars.py (rail stations: its
"rail" key). Like b2gen the city is BUILT, not grown: the scripts lay networks, zone, and plop civic, utility and station lots; the
simulator grows it afterwards (grow.txt). Mods are b2gen's agreed list; `funding max` after establish and before the save.

City A "Rail" (world cells; b2gen's district skeleton: 0 margin | 1-2 avenue | 3..62 quarter | 63-64 avenue | 65..124 quarter | 125
closing road | 126 power line | 127 margin; avenues run on to the S and E edges as `b2gen district --connect S,E` does):
  NW  residential quarter (blocks 6x6): block columns 0-4 R (high density), column 5 is the light-rail corridor (an unzoned window, no
      street across it: the quarter's east-west streets stop at its two north-south streets), columns 6-7 the commercial strip (C
      high density) beside the avenue. Civic blocks: school and police, high school, hospital and fire station, four plazas. Four bus
      stops (the only buses). Pumps on the pipe rows; no subway.
  corridor  one light-rail line (netline 8) down its middle with two light-rail stations (the line between R and C), a power line beside it
  NE  the rail quarter, no zones: a passenger rail loop (netline 1: x 68..96, z 10..40, corners are curves) with two passenger stations
      on its west leg beside the avenue (the R and C blocks lie 6-25 cells west of them); a spur south from the loop to the freight
      station; one rail edge connection, east from the loop to cell x 127 through a gap in the closing road
  SE  industrial quarter (blocks 8x8 zoned whole, high density); police and fire station in its civic block; the clean power plant and the
      waste-to-energy plant in the south band (--plant, default the hydrogen plant: 50,000, pollution 10 / 8 / 11) with the pole line
  SW  empty. Pumps and pipes: pipe rows under every street row of NW and SE, a trunk, a power line along the south.
The control variant (--no-freight-station) is the same file without the freight station's placelot line.

Rail stations are lot configurations (zone type 15, "plop" in the catalogue); how a station meets the rail (on it, beside it, with its
own pieces) is not known from the sources, so every station is a `placelot LOT x0 z0 -1 x1 z1` over a rectangle that covers the line and
the cells either side (facing -1: any), and the build log's "placed 0/1" says whether it took. rprobe.txt finds out on an empty tile
first (`placelot ... -2` lists every cell and facing the tool accepts).
"""
import argparse
import json
import os
import sys

sys.path[:0] = [os.path.dirname(os.path.abspath(__file__))]
import b2gen as B  # noqa: E402

RAIL, LIGHT, MONO = 1, 8, 9            # netline types (NativeNetworkTool.cpp: no type >= 13)
STATION_KINDS = ("passenger", "freight", "light", "monorail")
REGION = "medium-n"                    # region "OCB B2 N": the medium tile at region cell 3,3 between four empty medium tiles
LOOP = dict(x0=68, x1=96, z0=10, z1=40)    # the passenger rail loop (NE)
EDGE_Z, SPUR_X, SPUR_Z1 = 25, 90, 54       # the edge connection leaves the loop's east leg at z 25; the freight spur runs south from its south leg
GAP = (20, 30)                             # the closing road along x 125 is cut for z 20..30: the rail leaves through it
FREIGHT_AT, STATIONS_AT = (86, 46, 94, 52), [(65, 16, 70, 20), (65, 32, 70, 36)]   # placelot rectangles (the lines pass through them;
# the passenger rectangles start at x 65, beside the avenue at 63-64, so a station there touches the avenue and the west leg)
FREIGHT_STREET = (92, 53, 62)                                  # a street from the freight station south to the avenue at z 63


def pick_rail(ex, kind, fragment=""):
    rows = [r for r in ex["rail"] if r["kind"] == kind and fragment.lower() in r["name"].lower() and "subway" not in r["name"].lower()]
    if not rows:
        sys.exit(f"no {kind} station {fragment!r} in the catalogue ({[r['name'] for r in ex['rail']]}): regenerate exemplars.json with this b2exemplars.py")
    return rows[0]


def zone_block(L, q, i, k, kind, zoned, stop=None):
    """The block's zones, as b2gen's District.stamp: two back-to-back rows of lots (an industrial block whole); `stop`: one corner cell left
    for a bus stop (not used here: A has four stops in the strips)."""
    x0, z0, x1, z1 = q.block(i, k)
    rects = [(x0, z0, x1, z1)] if kind == "I" else [(x0, z0, x1, z0 + q.depth // 2 - 1), (x0, z0 + q.depth // 2, x1, z1)]
    for r in rects:
        zoned.append([kind, q.name, *r])
        L.append(f"zonerect {dict(R=B.R_HIGH, C=B.C_HIGH, I=B.I_HIGH)[kind]} {r[0]} {r[1]} {r[2]} {r[3]}")


def city_a(outdir, ex, a):
    d = B.District(0, 0, "")
    nw, sw, ne, se = d.quarters
    assert (nw.name, sw.name, ne.name, se.name) == ("NW", "SW", "NE", "SE")
    corridor = nw.window(5, 1, 1, 6)                     # x 40..45, z 15..55: no zones, no street across it
    lx = corridor[0] + 3                                  # the light-rail line's column
    L = [o.format(*a.city) for o in B.OPEN] + ["establish"] + ["funding max"] + ["citystate open"]

    # ---- networks: every east-west drag whole on empty land, then every north-south one (b2gen drags()) -----------------------------
    far = 127 if "E" in a.connect else 125
    south = 127 if "S" in a.connect else 125
    ew = [(B.AVENUE, 2, 1, far), (B.AVENUE, 64, 1, far), (B.ROAD, 125, 1, 125)]
    ns = [(B.AVENUE, 2, 1, south), (B.AVENUE, 64, 1, south), (B.ROAD, 125, 1, GAP[0] - 1), (B.ROAD, 125, GAP[1] + 1, 125)]
    for q in (nw, se):
        e, n = d.streets(only=q)
        ew, ns = ew + e, ns + n
    lp = LOOP
    ew += [(RAIL, lp["z0"], lp["x0"], lp["x1"]), (RAIL, lp["z1"], lp["x0"], lp["x1"]), (RAIL, EDGE_Z, lp["x1"], 127)]
    ns += [(RAIL, lp["x0"], lp["z0"], lp["z1"]), (RAIL, lp["x1"], lp["z0"], lp["z1"]), (RAIL, SPUR_X, lp["z1"], SPUR_Z1),
           (LIGHT, lx, corridor[1] + 1, corridor[3] - 1), (B.STREET, *FREIGHT_STREET)]   # the freight station's road access
    L += B.drags(ew, ns)
    roads = list(L)       # roadtest.txt: the same drags on an empty tile

    # ---- zones ------------------------------------------------------------------------------------------------------------------
    zoned = []
    for q in (nw, se):
        for k in range(q.nz):
            for i in range(q.nx):
                if (i, k) in q.civic or q.in_window(i, k):
                    continue
                zone_block(L, q, i, k, "I" if q.kind == "I" else ("C" if i >= 6 else "R"), zoned)

    # ---- plopped lots: civic, utilities, transit, stations ------------------------------------------------------------------
    svc = ex["services"]
    lots = {"elementary": B.pick(svc["elementary"], a.elementary), "high": B.pick(svc["high"], a.high), "health": B.pick(svc["health"], a.health),
            "police": B.pick(svc["police"], a.police), "fire": B.pick(svc["fire"], a.fire), "plant": B.pick(ex["power"], a.plant),
            "wte": B.pick(ex["power"], "WastetoEnergy"), "pump": B.pick(ex["water"], a.pump), "bus": ex["transit"]["bus"][0],
            "park": B.pick(ex["parks"], a.park), "passenger": pick_rail(ex, "passenger"), "light": pick_rail(ex, "light"),
            "freight": pick_rail(ex, "freight")}
    planned = []

    def plop(what, q, x0, z0, x1, z1, pin=False, comment=""):
        planned.append([what, q.name if q else "", lots[what]["lot"], x0, z0, x1, z1])
        at = (x0 + (x1 - x0) // 2, z0 + (z1 - z0) // 2) * 2 if pin else (x0, z0, x1, z1)
        L.append(f"placelot {lots[what]['lot']} {at[0]} {at[1]} -1 {at[2]} {at[3]}   # {what}{' ' + q.name if q else ''}{comment}")

    blocks = sorted(nw.civic, key=lambda b: (b[1], b[0]))
    for what, b in (("elementary", 0), ("police", 0), ("high", 1), ("health", 2), ("fire", 2), ("park", 3), ("park", 3), ("park", 3), ("park", 3)):
        plop(what, nw, *nw.block(*blocks[b]))
    for what in ("police", "fire"):
        plop(what, se, *se.block(*sorted(se.civic)[0]))
    z, x1 = se.band_z[0], se.ix + 57                       # the plants in the south band, from the south-east corner westward, as b2gen
    for n, what in enumerate(["plant"] * a.plants + ["wte"] * a.wte):
        w, dep = lots[what]["size"]
        assert dep <= se.band and x1 - w + 1 >= se.ix + se.sw, f"{lots[what]['name']} {lots[what]['size']} does not fit the south band"
        plop(what, se, x1 - w + 1, z, x1, z + dep - 1)
        x1 -= w + 1
    rows = [z for z in nw.street_z if nw.iz < z + 1 <= nw.iz + 59]
    se_rows = list(se.street_z)                            # the band street (the last) too: its pipe row runs under the plants
    assert a.pumps <= 2 * len(rows), f"--pumps at most {2 * len(rows)}"
    pumps = []
    for n in range(a.pumps):                                # a pipe row's pump in the east strip first, then one in the west strip
        x, zz = (nw.ix + 57, nw.ix + 1)[n // len(rows)], rows[n % len(rows)] + 1
        plop("pump", nw, x, zz, x, zz)
        pumps.append((x, zz))
    for n, zz in enumerate(rows[:a.buses]):                 # few bus stops: the east strip's cells beside the avenue
        plop("bus", nw, nw.ix + 59, zz + 1, nw.ix + 59, zz + 1)
    for n, (zl, zh) in enumerate(((20, 30), (40, 50))):     # light-rail stations on the corridor's line, a rectangle over the line and both flanks
        plop("light", nw, corridor[0], zl, corridor[2], zh, comment=f"   # {n + 1}: the line is column {lx}, z {corridor[1] + 1}..{corridor[3] - 1}")
    for n, r in enumerate(STATIONS_AT):
        plop("passenger", None, *r, comment=f" {n + 1}: the west leg is column {lp['x0']}")
    if a.freight_station:
        plop("freight", None, *FREIGHT_AT, comment=f": the spur is column {SPUR_X}, z {lp['z1']}..{SPUR_Z1}")

    # ---- pipes, power lines -------------------------------------------------------------------------------------------------
    pipe_rows = sorted({zz + 1 for zz in rows} | {zz + 1 for zz in se_rows} | {66})   # 66: a row across the empty SW (a pass waters 6 cells either side)
    trunk = nw.ix + 56
    assert all(b - c >= 2 for c, b in zip(pipe_rows, pipe_rows[1:])) and max(b - c for c, b in zip([1] + pipe_rows, pipe_rows + [126])) <= 13
    L.append(f"netline {B.PIPE} {trunk} 4 {trunk} {pipe_rows[-1]}")
    L += [f"netline {B.PIPE} 2 {zz} 124 {zz}" for zz in pipe_rows]
    L.append(f"netline {B.PIPE} 124 {pipe_rows[0]} 124 {pipe_rows[-1]}")
    spare, wpole, epole = 126, nw.ix + 58, se.ix + 58
    L += [f"powerline {wpole} {spare} {wpole} 7   # NW pole line", f"powerline {epole} {spare} {epole} 58   # SE pole line on into NE, south of the rail",
          f"powerline {wpole} {spare} {epole} {spare}   # the two joined along the south",
          f"powerline {epole} 58 65 58   # NE: east-west south of the freight spur", f"powerline 65 58 65 {STATIONS_AT[1][3] + 1}   # NE: x 65 up to the second passenger station (not through its rectangle)",
          f"powerline 65 {STATIONS_AT[1][1] - 1} 65 {STATIONS_AT[0][3] + 1}   # NE: x 65 between the two passenger stations",
          f"powerline {corridor[2]} {corridor[1]} {corridor[2]} {corridor[3]}   # the light-rail corridor's east column (x 40-42 stay free for the stations)"]

    # ---- reports and the first save ----------------------------------------------------------------------------------------
    L += ["frames 60", "lotsrect 0 0 127 127", "decline", "powerplants", f"pipecells {pumps[-1][0]} {pumps[-1][1]}",
          f"netcells {lp['x0'] - 2} {lp['z0'] - 2} {lp['x0'] + 3} {lp['z0'] + 3}", f"netcells {lp['x0'] - 2} {STATIONS_AT[0][1] - 2} {lp['x0'] + 3} {STATIONS_AT[1][3] + 2}",
          f"netcells {lx - 1} {corridor[1]} {lx + 1} {corridor[3]}", f"netcells {SPUR_X - 3} {SPUR_Z1 - 12} {SPUR_X + 3} {SPUR_Z1 + 2}",
          f"netcells {lp['x1']} {EDGE_Z - 2} 127 {EDGE_Z + 2}", "trains 8", "modesplit built", "funding max", "funding report", "landfill", "zonecapacity",
          "citystate built", "savecity", "wait 3000", "citystate saved", "quit"]

    cells = {k: sum((r[4] - r[2] + 1) * (r[5] - r[3] + 1) for r in zoned if r[0] == k) for k in "RCI"}
    days = a.years * 365
    ind = [r for r in zoned if r[0] == "I"][0]
    G = [o.format(*a.city) for o in B.OPEN] + ["citystate begin", "simspeed 2", "frames 60", "simprofile reset", f"simdays {days} {days * 2000}",
         "simprofile", "citystate end", "decline", "fires", "pipebursts", "modesplit end", "trains 8", "lotsrect 0 0 127 127", "zonecapacity", "powerplants",
         "budget", "funding report", "landfill", "pollutionfx 4", "triprect {} {} {} {}".format(*nw.block(1, 1)),
         "freightprobe {} {} {} {}".format(*ind[2:]), "savecity", "wait 3000", "citystate saved", "quit"]
    layout = {"city": "A", "variant": a.variant, "freight_station": a.freight_station, "tile": list(a.city), "size": REGION, "options": {k: v for k, v in vars(a).items() if k not in ("cmd", "outdir", "exemplars")},
              "quarters": [{"name": q.name, "kind": q.kind, "block": [q.width, q.depth], "rect": [q.ix, q.iz, q.ix + 59, q.iz + 59]} for q in d.quarters],
              "corridor": corridor, "zoned_cells": cells, "zonerects": zoned,
              "rail": {"loop": lp, "edge_connection": [127, EDGE_Z], "road_gap": list(GAP), "spur": [SPUR_X, lp["z1"], SPUR_Z1], "light_rail": [lx, corridor[1] + 1, corridor[3] - 1],
                       "station_rects": {"passenger": STATIONS_AT, "freight": FREIGHT_AT, "light": [[corridor[0], 20, corridor[2], 30], [corridor[0], 40, corridor[2], 50]]}},
              "lots": {k: {c: v for c, v in r.items() if c != "exclusion"} for k, r in lots.items()}, "planned": planned,
              "capacity": {"power": a.plants * lots["plant"]["output"] + a.wte * lots["wte"]["output"], "water": len(pumps) * lots["pump"]["output"]},
              "years_per_chunk": a.years}
    os.makedirs(outdir, exist_ok=True)
    put = lambda name, lines: open(os.path.join(outdir, name), "w").write("\n".join(lines) + "\n")
    if a.freight_station:
        put("build.txt", L)
        put("grow.txt", G)
        put("layout.json", [json.dumps(layout, indent=1)])
        rt = [o.format(*a.city) for o in B.OPEN] + ["establish"] + roads[len(B.OPEN) + 3:] + [
            f"netcells {lp['x0'] - 2} {lp['z0'] - 2} {lp['x0'] + 3} {lp['z0'] + 3}", f"netcells {lx - 1} {corridor[1] - 1} {lx + 1} {corridor[1] + 2}",
            f"netcells {lp['x1']} {EDGE_Z - 2} 127 {EDGE_Z + 2}", f"netcells {SPUR_X - 2} {lp['z1'] - 1} {SPUR_X + 2} {lp['z1'] + 2}", "trains 4", "quit"]
        put("roadtest.txt", rt)
    else:
        put("build_control.txt", L)
    print(f"city A{'' if a.freight_station else ' control (no freight station)'}: {outdir}: {sum(l.startswith('netline') for l in L)} netline "
          f"({sum(l.startswith(f'netline {RAIL} ') for l in L)} rail, {sum(l.startswith(f'netline {LIGHT} ') for l in L)} light rail), "
          f"{sum(l.startswith('powerline') for l in L)} powerline, {len(zoned)} zonerect, {len(planned)} placelot ({sum(p[0] in STATION_KINDS for p in planned)} stations); "
          f"zoned cells R {cells['R']} C {cells['C']} I {cells['I']}; rated power {layout['capacity']['power']}, water {layout['capacity']['water']}")
    return 0


def probe(out, ex, city):
    """rprobe.txt: what no kit script has done yet, on an empty 128 tile at 10 cells' spacing (no two parallel lines adjacent)."""
    p = lambda what: pick_rail(ex, what)["lot"]
    L = [o.format(*city) for o in B.OPEN] + ["establish", "citystate open", "# --- straight and curved drags: rail ---",
         f"netline {RAIL} 10 10 40 10   # rail east-west", f"netline {RAIL} 50 10 50 40   # rail north-south",
         f"netline {RAIL} 10 20 30 30   # rail: a drag that is neither (the tool's own bend)", f"netline {RAIL} 60 20 80 40   # rail: 45 degrees",
         f"netline {RAIL} 10 50 40 50   # a loop: two sides and the corner curves",
         f"netline {RAIL} 10 50 10 70", f"netline {RAIL} 10 70 40 70", f"netline {RAIL} 40 50 40 70",
         "netcells 8 8 12 12", "netcells 48 8 52 12", "netcells 8 48 12 52", "netcells 38 68 42 72",
         "# --- light rail and monorail ---", f"netline {LIGHT} 70 10 100 10   # light rail east-west", f"netline {LIGHT} 100 10 100 40   # light rail: corner",
         f"netline {MONO} 70 50 100 50   # monorail east-west", f"netline {MONO} 100 50 100 70   # monorail: corner", "netcells 98 8 102 12", "netcells 98 48 102 52",
         "# --- crossings (the city avoids them): rail over a road, rail over an avenue, light rail over a street ---",
         f"netline {B.ROAD} 10 100 60 100", f"netline {RAIL} 30 90 30 110   # rail across a road",
         f"netline {B.AVENUE} 70 100 110 100", f"netline {RAIL} 90 90 90 110   # rail across an avenue",
         f"netline {B.STREET} 70 80 110 80", f"netline {LIGHT} 80 74 80 86   # light rail across a street",
         "netcells 28 98 32 102", "netcells 88 98 92 102", "netcells 78 78 82 82",
         "# --- the edge connection: rail from open land to the east edge cell (the neighbour connection) ---", f"netline {RAIL} 104 44 127 44", "netcells 124 42 127 46", "neighbors",
         "# --- stations: the fits the tool accepts (-2 lists every cell and facing), then one of each placed ---"]
    for kind, rect in (("passenger", (45, 14, 55, 26)), ("passenger", (12, 4, 20, 14)), ("freight", (8, 66, 20, 74)), ("light", (74, 6, 86, 14)),
                       ("monorail", (74, 46, 86, 54))):
        L += [f"placelot {p(kind)} {rect[0]} {rect[1]} -2 {rect[2]} {rect[3]}   # {kind}: every fit near the line", f"placelot {p(kind)} {rect[0]} {rect[1]} -1 {rect[2]} {rect[3]}   # {kind}"]
    L += ["netcells 48 18 52 24", "netcells 74 6 86 14", "netcells 74 46 86 54", "trains 8", "citystate probe0",
          "# --- a year simulated, then the reports ---", "simspeed 2", "frames 60", "simdays 365 730000", "citystate probe1", "decline", "fires", "modesplit probe",
          "trains 8", "freightprobe 8 66 20 74", "freightprobe 45 14 55 26", "netends 20", "quit"]
    with open(out, "w") as f:
        f.write("\n".join(L) + "\n")
    print(f"probe: {out} ({sum(l.startswith('netline') for l in L)} netline, {sum(l.startswith('placelot') for l in L)} placelot)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("city"); c.add_argument("outdir"); c.add_argument("exemplars")
    c.add_argument("--variant", choices=["A", "B", "C"], default="A", help="the city (B and C are written in slice 3)")
    c.add_argument("--no-freight-station", dest="freight_station", action="store_false", help="the control: the same city without the freight station (build_control.txt only)")
    c.add_argument("--city", default=None, help="region cell of the tile to open (default 3,3)")
    c.add_argument("--connect", default="S,E", help="S,E: the avenues run on to the south / east edge (neighbour connections; the same as D1's city)")
    c.add_argument("--years", type=int, default=5, help="game years of one growth chunk (grow.txt)")
    c.add_argument("--plants", type=int, default=1); c.add_argument("--wte", type=int, default=1)
    c.add_argument("--pumps", type=int, default=16); c.add_argument("--buses", type=int, default=4, help="bus stops in the east strip (few)")
    for name, default in (("plant", "HydrogenPowerPlant"), ("pump", "WaterPumpingStation_1F49"), ("elementary", "larger_elementary"),
                          ("high", "large-high-school"), ("health", "LargeMedicalCenter"), ("police", "DeluxePrecinct"), ("fire", "4engineStationHouse"), ("park", "Plaza3")):
        c.add_argument("--" + name, default=default, help="exemplar name fragment")
    r = sub.add_parser("probe"); r.add_argument("out"); r.add_argument("exemplars"); r.add_argument("--city", default=None)
    k = sub.add_parser("check"); k.add_argument("exemplars"); k.add_argument("mods"); k.add_argument("scripts", nargs="+"); k.add_argument("--growth", action="store_true")
    a = ap.parse_args()
    if a.cmd == "check":
        return B.check(json.load(open(a.exemplars)), a.mods, a.scripts, REGION, a.growth)
    a.city = [int(v) for v in a.city.split(",")] if a.city else list(B.REGIONS[REGION][3])
    ex = json.load(open(a.exemplars))
    if a.cmd == "probe":
        return probe(a.out, ex, a.city)
    if a.variant != "A":
        sys.exit(f"--variant {a.variant}: city {a.variant} is written in slice 3 (this hook only names it)")
    a.connect = a.connect.upper()
    return city_a(a.outdir, ex, a)


if __name__ == "__main__":
    sys.exit(main())
