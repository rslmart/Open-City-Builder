#!/usr/bin/env python3
"""OCB-D2 small-city generator (cities A "Rail", later B and C): scripts for the 128 medium tile of region "OCB B2 N", tile 3,3.

  d2gen.py city OUTDIR EXEMPLARS.json [--variant A] [--no-freight-station] [options]
                                            OUTDIR/{build.txt, grow.txt, layout.json, roadtest.txt}   (--no-freight-station: build_control.txt only)
  d2gen.py probe OUT.txt EXEMPLARS.json     rprobe.txt: the rail / light-rail / monorail / station probe for an empty 128 tile
  d2gen.py check EXEMPLARS.json MODS.conf SCRIPT... [--growth]    b2gen.py check (the mods / cheat check; exit 1 on a finding)
  d2gen.py catchments BUILD.txt LAYOUT.json [-v]   catchment_findings: each station's walking catchment, pair distances, freight costs (exit 1 on a finding)

Reuses b2gen.py (the district and quarter geometry, drag ordering, OPEN, check) and the catalogue of b2exemplars.py (rail stations: its
"rail" key). Like b2gen the city is BUILT, not grown: the scripts lay networks, zone, and plop civic, utility and station lots; the
simulator grows it afterwards (grow.txt). Mods are b2gen's agreed list; `funding max` after establish and before the save.

City A "Rail" (world cells; b2gen's district skeleton: 0 margin | 1-2 avenue | 3..62 quarter | 63-64 avenue | 65..124 quarter | 125
closing road | 126 power line | 127 margin).
Redesign 1 (2026-12-18, after the zero-transit diagnosis: no home within walking reach of a station, light rail linking homes to
homes, the freight station beaten by a nearby road exit). Every line now links a home end to a job end; catchment_findings checks it.
  NW  blocks 6x6: homes (R high) in block rows 0-4 (row 4's middle block holds four plazas), shops (C high) in rows 5-7, civic (school
      and police, high school, hospital and fire station) in column 2 of rows 5-7. The light rail (netline 8) runs straight north-south
      at x 40 from z 8 to 61, crossing the east-west streets, with a street on each side (39, 41: block column 5 zones x 42..45); L1 at
      z 9..11 in the home rows, L2 at z 58..60 in the shop rows. Four bus stops on block corners (homes z 8 and 22, shops z 57).
  NE  homes in block rows 0-3 (z 10..44) between east-west roads; the passenger rail (netline 1) runs straight north-south at x 94
      (where NE's street would be) from z 6 into SE at z 99, crossing NE's roads, the avenue z 63-64 and SE's roads z 73 / 82 / 91;
      P1 at x 91..93 z 14..15 fronts a street at x 90.
  SE  industry (I high, blocks 8x8 whole), none touching rail; P2 at x 92..93 z 92..94 fronts the road z 91; the freight station at
      x 116..118 z 107..108 fronts the street z 109, the freight line along its north side runs east to the edge cell (127, 106) through
      a gap in the closing road. Police and fire station in the civic block; the power plant and the waste-to-energy plant in the band.
  Road exits: the avenues z 64 and x 64 stop at the closing road, so road freight leaves by the avenues z 2 and x 2, across the city.
  SW  empty. Pipes: rows under every NW and SE street row, a trunk; pole lines in NW's and SE's east strips (SE's on through NE) and
      along the south. Buildings and zoned cells wire a radius-2 neighbourhood (PowerSimulator.cpp UpdateWireBits ~505-522), so
      every station is powered through the lots and zones beside it and no line runs to one.
The control variant (--no-freight-station) is the same file without the freight station's placelot line.

Rail stations (researched 2026-12-18 from the lot and building exemplars and native/src; see station_rect()): each is placed at an exact
centre cell and facing, `placelot LOT X Z FACING` (X Z is the lot's centre cell as the place-lot tool takes it). A passenger or freight
station carries no network piece (no type-7 lot object), so it cannot stand on track (CanCreatePloppedLot refuses a network cell no lot
piece takes, code 3): it stands BESIDE the line and its transit switch (building property 0xe90e25a1) joins any neighbour cell on any
side: passenger walk/car from a road, street or avenue and trains from rail; freight trucks from a road and freight trains out to rail.
A light-rail (or monorail) station carries three in-line pieces of its own network along its long axis (edge masks 0 / 0x00020002,
straight only), so it stands ON a straight stretch of the line, its switch letting trains in and out only through its two short ends
and pedestrians in from any side. Every station's front (facing 0 N, 1 E, 2 S, 3 W) is the side with the road, as the tool's own
facing choice (GetLotFacingStreetCount) has it. Lines are laid before the stations. rprobe.txt places one of each the same way and
lists every fit (`-2`) around it first.
"""
import argparse
import collections
import json
import os
import sys

sys.path[:0] = [os.path.dirname(os.path.abspath(__file__))]
import b2gen as B  # noqa: E402

RAIL, LIGHT, MONO = 1, 8, 9            # netline types (NativeNetworkTool.cpp: no type >= 13)
STATION_KINDS = ("passenger", "freight", "light", "monorail")
REGION = "medium-n"                    # region "OCB B2 N": the medium tile at region cell 3,3 between four empty medium tiles
FACE = "NESW"                              # placelot facing 0..3: the lot's front (road) side
# City A, redesign 1 (2026-12-18, after the zero-transit diagnosis): every line links a home end to a job end.
EL_X, EL_Z = 40, (8, 61)                   # the light rail: straight north-south at x 40 through NW, crossing its east-west streets
EL_STREET = 41                             # the street on the line's east side (x 39, NW's own street, is on its west side)
PR_X, PR_Z = 94, (6, 99)                   # the passenger rail: straight north-south at x 94 from NE's band into SE (NE's street x 94 is not laid)
P1_STREET = (90, 9, 18)                    # the street in front of P1 (between NE's roads at z 9 and 18)
FREIGHT_Z, FREIGHT_X0 = 106, 116           # the freight line: east-west at z 106 from the freight station's north side to the edge cell x 127
GAP = (105, 107)                           # the closing road along x 125 is cut for z 105..107: the freight line leaves through it
NE_ROWS = 4                                # NE: homes in block rows 0-3 (z 10..44), its east-west lines are roads (rail x road is verified)
SE_RAIL_ROWS = (73, 82, 91)                # SE's east-west lines the passenger rail crosses: laid as roads, not streets
# Stations: (kind, centre x, centre z, facing, rail, end): rail = the side the station's track lies on ("on": the lot carries it in line),
# end = the trip end its walking catchment serves (catchment_findings checks it)
STATIONS = [("light", 40, 10, 3, "on", "home"), ("light", 40, 59, 3, "on", "job"),           # L1 in NW's home rows, L2 in its shop rows; streets x 39 / 41
            ("passenger", 92, 14, 3, "E", "home"), ("passenger", 92, 93, 0, "E", "job"),     # P1 x 91..93 z 14..15 front W (street x 90); P2 x 92..93 z 92..94 front N (road z 91)
            ("freight", 117, 107, 2, "N", "job")]                                          # x 116..118 z 107..108: the freight line north, the street z 109 south
# Bus stops (one cell, a block's corner left unzoned, on two streets): (x, z, end). The pairs' catchments lie > 22 street cells apart.
BUS_STOPS = [(12, 8, "home"), (12, 22, "home"), (12, 57, "job"), (26, 57, "job")]
# rprobe.txt's stations: (kind, centre x, z, facing, -2 search rectangle, rail side or "on"), each beside / on a probe line with a road in front
PROBE_STATIONS = [("passenger", 52, 20, 1, (48, 16, 56, 25), "W"), ("passenger", 15, 8, 0, (11, 5, 20, 12), "S"),
                  ("freight", 15, 71, 2, (11, 68, 20, 75), "N"), ("light", 80, 10, 2, (76, 7, 84, 13), "on"), ("monorail", 80, 50, 2, (76, 47, 84, 53), "on")]
# Catchments (catchment_findings): the game's walking reach and minutes per 16 m cell (the zero-transit diagnosis, from the traffic
# simulator's tunables): a lot starts only on the network cells it touches (MaxDistanceOriginToNetwork 1) and walks only on road,
# street, avenue cells; a transit-preferring commuter affords ~7-13 walking cells in all, so 4 at each end.
WALK_STEPS, LOT_DEPTH, MIN_CELLS, MIN_PAIR = 4, 3, 40, 22
TRUCK = {0: 0.031, 3: 0.0457, 6: 0.024}    # truck (car) minutes per cell on road, street, avenue
FREIGHT_TRAIN = 0.0064                     # freight train minutes per rail cell (station time factor 0)
JOB_LOTS = ("elementary", "high", "health", "police", "fire", "plant", "wte")


def station_rect(size, x, z, facing):
    """The cells a lot of catalogue size [sizeX, sizeZ] covers when placed at centre cell (x, z) with `facing`
    (cSC4ViewInputControlPlaceLot::GetLotCenterAndCellCoverage: facing 1 / 3 swap the sizes; an odd size n covers c - n/2 .. c + n/2,
    an even one c + 1 - n/2 .. c + n/2, since the tool rounds the cell centre to the cell's far corner)."""
    sx, sz = (size[1], size[0]) if facing in (1, 3) else (size[0], size[1])
    span = lambda c, n: (c - n // 2, c + n // 2) if n % 2 else (c + 1 - n // 2, c + n // 2)
    (x0, x1), (z0, z1) = span(x, sx), span(z, sz)
    return x0, z0, x1, z1


def side_cells(rect, side):
    """The cells just outside one side (N, E, S, W) of a rectangle."""
    x0, z0, x1, z1 = rect
    return {"N": [(x, z0 - 1) for x in range(x0, x1 + 1)], "S": [(x, z1 + 1) for x in range(x0, x1 + 1)],
            "W": [(x0 - 1, z) for z in range(z0, z1 + 1)], "E": [(x1 + 1, z) for z in range(z0, z1 + 1)]}[side]

def pick_rail(ex, kind, fragment=""):
    rows = [r for r in ex["rail"] if r["kind"] == kind and fragment.lower() in r["name"].lower() and "subway" not in r["name"].lower()]
    if not rows:
        sys.exit(f"no {kind} station {fragment!r} in the catalogue ({[r['name'] for r in ex['rail']]}): regenerate exemplars.json with this b2exemplars.py")
    return rows[0]


def zone_rect(L, zoned, kind, q, x0, z0, x1, z1):
    if x0 <= x1 and z0 <= z1:
        zoned.append([kind, q.name, x0, z0, x1, z1])
        L.append(f"zonerect {dict(R=B.R_HIGH, C=B.C_HIGH, I=B.I_HIGH)[kind]} {x0} {z0} {x1} {z1}")


def zone_block(L, zoned, q, kind, x0, z0, x1, z1, stop=None):
    """A block's zones as b2gen's District.stamp: two back-to-back rows of lots (an industrial block whole); `stop`: the block's corner
    cell left unzoned for a bus stop (the cells behind it front the north-south street)."""
    half = z1 - z0 + 1 if kind == "I" else (z1 - z0 + 1) // 2
    if stop is None:
        zone_rect(L, zoned, kind, q, x0, z0, x1, z0 + half - 1)
    else:
        sx = stop[0]
        zone_rect(L, zoned, kind, q, x0 + (sx == x0), z0, x1 - (sx == x1), z0 + half - 1)
        zone_rect(L, zoned, kind, q, sx, z0 + 1, sx, z0 + half - 1)
    if kind != "I":
        zone_rect(L, zoned, kind, q, x0, z0 + half, x1, z1)


def city_a(outdir, ex, a):
    d = B.District(0, 0, "")
    nw, sw, ne, se = d.quarters
    assert (nw.name, sw.name, ne.name, se.name) == ("NW", "SW", "NE", "SE")
    L = [o.format(*a.city) for o in B.OPEN] + ["establish"] + ["funding max"] + ["citystate open"]

    # ---- networks: every east-west drag whole on empty land, then every north-south one (b2gen drags()) -----------------------------
    # The road exits nearest SE are dropped (avenue z 64 stops at the closing road x 125, avenue x 64 at the closing road z 125): road
    # freight leaves by the avenues z 2 (east edge) and x 2 (south edge) only, across the city.
    far = 127 if "E" in a.connect else 125
    south = 127 if "S" in a.connect else 125
    ew = [(B.AVENUE, 2, 1, far), (B.AVENUE, 64, 1, 125), (B.ROAD, 125, 1, 125)]
    ns = [(B.AVENUE, 2, 1, south), (B.AVENUE, 64, 1, 125), (B.ROAD, 125, 1, GAP[0] - 1), (B.ROAD, 125, GAP[1] + 1, 125)]
    e, n = d.streets(only=nw)                             # NW whole: its east-west streets run through the light rail at x 40
    ew, ns = ew + e, ns + n + [(B.STREET, EL_STREET, nw.street_z[0], 63)]
    e, n = d.streets(only=se)
    ew += [(B.ROAD if z in SE_RAIL_ROWS else t, z, x0, x1) for t, z, x0, x1 in e]
    ns += n
    ne_z = ne.street_z[:NE_ROWS + 1]                       # NE: the roads north of and between its home rows
    ew += [(B.ROAD, z, 64, 125) for z in ne_z]
    ns += [(B.STREET, x, ne_z[0], ne_z[-1]) for x in ne.street_x if x != PR_X] + [(B.STREET, *P1_STREET)]
    ew += [(RAIL, FREIGHT_Z, FREIGHT_X0, 127)]
    ns += [(RAIL, PR_X, *PR_Z), (LIGHT, EL_X, *EL_Z)]
    L += B.drags(ew, ns)
    roads = list(L)       # roadtest.txt: the same drags on an empty tile

    # ---- zones ------------------------------------------------------------------------------------------------------------------
    # NW: homes in block rows 0-4 (row 4's middle block holds the plazas), shops in rows 5-7, civic in column 2 of rows 5-7; block
    # column 5 (x 40..45) gives x 40 to the light rail and x 41 to its street (zones x 42..45). NE: homes in rows 0-3; block column 3
    # (x 88..93) gives row 0's x 90 to P1's street (zones x 88..89 and x 91..93 around P1). SE: industry whole, none touching rail (a
    # one-cell buffer: x 93 beside the passenger rail, z 105 and x 114..115 beside the freight line).
    zoned = []
    nw_civic = [(2, 5), (2, 6), (2, 7)]
    plaza = (3, 4)
    stops = {(x, z): end for x, z, end in BUS_STOPS}
    for k in range(nw.nz):
        for i in range(nw.nx):
            if (i, k) in nw_civic or (i, k) == plaza:
                continue
            x0, z0, x1, z1 = nw.block(i, k)
            if i == 5:
                x0 = EL_STREET + 1
            stop = next(((x, z) for x, z in stops if x0 <= x <= x1 and z == z0), None)
            zone_block(L, zoned, nw, "R" if k <= 4 else "C", x0, z0, x1, z1, stop)
    p1 = station_rect(pick_rail(ex, "passenger")["size"], *STATIONS[2][1:4])
    for k in range(NE_ROWS):
        for i in range(ne.nx):
            x0, z0, x1, z1 = ne.block(i, k)
            if x0 <= P1_STREET[0] <= x1 and k == 0:
                zone_rect(L, zoned, "R", ne, x0, z0, P1_STREET[0] - 1, z1)
                zone_rect(L, zoned, "R", ne, P1_STREET[0] + 1, z0, x1, p1[1] - 1)
                zone_rect(L, zoned, "R", ne, P1_STREET[0] + 1, p1[3] + 1, x1, z1)
            else:
                zone_block(L, zoned, ne, "R", x0, z0, x1, z1)
    p2 = station_rect(pick_rail(ex, "passenger")["size"], *STATIONS[3][1:4])
    for k in range(se.nz):
        for i in range(se.nx):
            if (i, k) in se.civic:
                continue
            x0, z0, x1, z1 = se.block(i, k)
            if x0 <= PR_X <= x1 and z0 <= PR_Z[1] + 1:      # beside the passenger rail: a buffer column, and P2's cells
                x1 = PR_X - 2
                if z0 <= p2[3] and p2[1] <= z1:
                    x1 = p2[0] - 1
            if z0 <= FREIGHT_Z <= z1 and x1 >= FREIGHT_X0 - 1:   # the freight line's block: north of the buffer row, west of the station
                zone_block(L, zoned, se, "I", x0, z0, x1, FREIGHT_Z - 2)
                zone_block(L, zoned, se, "I", x0, FREIGHT_Z, FREIGHT_X0 - 3, z1)
                continue
            zone_block(L, zoned, se, "I", x0, z0, x1, z1)

    # ---- plopped lots: civic, utilities, transit, stations ------------------------------------------------------------------
    svc = ex["services"]
    lots = {"elementary": B.pick(svc["elementary"], a.elementary), "high": B.pick(svc["high"], a.high), "health": B.pick(svc["health"], a.health),
            "police": B.pick(svc["police"], a.police), "fire": B.pick(svc["fire"], a.fire), "plant": B.pick(ex["power"], a.plant),
            "wte": B.pick(ex["power"], "WastetoEnergy"), "pump": B.pick(ex["water"], a.pump), "bus": ex["transit"]["bus"][0],
            "park": B.pick(ex["parks"], a.park), "passenger": pick_rail(ex, "passenger"), "light": pick_rail(ex, "light"),
            "freight": pick_rail(ex, "freight")}
    planned = []

    def plop(what, q, x0, z0, x1, z1, comment=""):
        planned.append([what, q.name if q else "", lots[what]["lot"], x0, z0, x1, z1])
        L.append(f"placelot {lots[what]['lot']} {x0} {z0} -1 {x1} {z1}   # {what}{' ' + q.name if q else ''}{comment}")

    for what, b in (("elementary", 0), ("police", 0), ("high", 1), ("health", 2), ("fire", 2)):
        plop(what, nw, *nw.block(*nw_civic[b]))
    for _ in range(4):
        plop("park", nw, *nw.block(*plaza))
    for what in ("police", "fire"):
        plop(what, se, *se.block(*sorted(se.civic)[0]))
    z, x1 = se.band_z[0], se.ix + 57                       # the plants in the south band, from the south-east corner westward, as b2gen
    for what in ["plant"] * a.plants + ["wte"] * a.wte:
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
    for x, zz, end in BUS_STOPS[:a.buses]:
        plop("bus", nw, x, zz, x, zz, f" ({end} end)")
    # A network's insert messages are only delivered on the next frame, and the zone developer then deletes any lot it finds
    # under an inserted piece (ZoneDeveloper.cpp ~383-410, as the original): a station placed in the same frame as its line
    # would be deleted at once. Let the queue drain first (a player always has frames between a drag and a plop).
    L.append("frames 2   # deliver the networks' insert messages before stations go on or beside them")
    for n, (kind, x, z, facing, rail, end) in enumerate(STATIONS):   # each station at its exact cell and facing (the module docstring)
        if kind == "freight" and not a.freight_station:
            continue
        r = station_rect(lots[kind]["size"], x, z, facing)
        planned.append([kind, "", lots[kind]["lot"], *r])
        L.append(f"placelot {lots[kind]['lot']} {x} {z} {facing}   # {kind} {n + 1} ({end} end): cells {r[0]},{r[1]}..{r[2]},{r[3]}, front {FACE[facing]} (road), "
                 + ("the line through it" if rail == "on" else f"rail {rail}"))
    frect = station_rect(lots["freight"]["size"], *STATIONS[4][1:4])

    # ---- pipes, power lines -------------------------------------------------------------------------------------------------
    # Every station touches a road, street or avenue; buildings and zoned cells wire a radius-2 neighbourhood (PowerSimulator.cpp
    # UpdateWireBits ~505-522), so stations are powered through their neighbours and no line runs to one; the SE pole line runs on
    # north through NE (split around the freight line).
    pipe_rows = sorted({zz + 1 for zz in rows} | {zz + 1 for zz in se_rows} | {66})   # 66: a row across the empty SW (a pass waters 6 cells either side)
    trunk = nw.ix + 56
    assert all(b - c >= 2 for c, b in zip(pipe_rows, pipe_rows[1:])) and max(b - c for c, b in zip([1] + pipe_rows, pipe_rows + [126])) <= 13
    L.append(f"netline {B.PIPE} {trunk} 4 {trunk} {pipe_rows[-1]}")
    L += [f"netline {B.PIPE} 2 {zz} 124 {zz}" for zz in pipe_rows]
    L.append(f"netline {B.PIPE} 124 {pipe_rows[0]} 124 {pipe_rows[-1]}")
    spare, wpole, epole = 126, nw.ix + 58, se.ix + 58
    L += [f"powerline {wpole} {spare} {wpole} 7   # NW pole line", f"powerline {epole} {spare} {epole} {FREIGHT_Z + 1}   # SE pole line, south of the freight line",
          f"powerline {epole} {FREIGHT_Z - 1} {epole} 5   # SE pole line on north through NE",
          f"powerline {wpole} {spare} {epole} {spare}   # the two joined along the south"]

    # ---- reports and the first save ----------------------------------------------------------------------------------------
    conn = netconn_rects(lots)
    L += ["frames 60", "lotsrect 0 0 127 127", "decline", "powerplants", f"pipecells {pumps[-1][0]} {pumps[-1][1]}"]
    L += [f"netconn {r[0]} {r[1]} {r[2]} {r[3]}" for r in conn]
    L += [f"netcells {PR_X - 1} 60 {PR_X + 1} 67", "trains 8", "modesplit built", "funding max", "funding report", "landfill", "zonecapacity",
          "citystate built", "savecity", "wait 3000", "citystate saved", "quit"]

    cells = {k: sum((r[4] - r[2] + 1) * (r[5] - r[3] + 1) for r in zoned if r[0] == k) for k in "RCI"}
    days = a.years * 365
    ind = [r for r in zoned if r[0] == "I"][0]
    G = [o.format(*a.city) for o in B.OPEN] + ["citystate begin", "simspeed 2", "frames 60", "simprofile reset", f"simdays {days} {days * 2000}",
         "simprofile", "citystate end", "decline", "fires", "pipebursts", "modesplit end", "trains 8", "lotsrect 0 0 127 127", "zonecapacity", "powerplants",
         "budget", "funding report", "landfill", "pollutionfx 4", "triprect {} {} {} {}".format(*nw.block(1, 1)),
         "freightprobe {} {} {} {}".format(*ind[2:]), "freightprobe {} {} {} {}".format(*frect), "savecity", "wait 3000", "citystate saved", "quit"]
    layout = {"city": "A", "variant": a.variant, "freight_station": a.freight_station, "tile": list(a.city), "size": REGION, "options": {k: v for k, v in vars(a).items() if k not in ("cmd", "outdir", "exemplars")},
              "quarters": [{"name": q.name, "kind": q.kind, "block": [q.width, q.depth], "rect": [q.ix, q.iz, q.ix + 59, q.iz + 59]} for q in d.quarters],
              "zoned_cells": cells, "zonerects": zoned, "networks": network_lines(L),
              "rail": {"passenger": [PR_X, *PR_Z], "light_rail": [EL_X, *EL_Z], "freight": [FREIGHT_X0, FREIGHT_Z, 127], "edge_connection": [127, FREIGHT_Z], "road_gap": list(GAP),
                       "stations": [{"kind": k, "at": [x, z], "facing": f, "rail": r, "end": e, "cells": list(station_rect(lots[k]["size"], x, z, f))}
                                    for k, x, z, f, r, e in STATIONS if k != "freight" or a.freight_station]},
              "bus_stops": [{"at": [x, z], "end": e} for x, z, e in BUS_STOPS[:a.buses]], "netconn": conn,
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
            f"netcells {EL_X - 1} {EL_Z[0] - 1} {EL_X + 1} {EL_Z[0] + 8}", f"netcells {PR_X - 1} {PR_Z[0]} {PR_X + 1} {PR_Z[0] + 5}",
            f"netcells {PR_X - 1} 60 {PR_X + 1} 67", f"netcells {FREIGHT_X0 - 1} {FREIGHT_Z - 2} 127 {FREIGHT_Z + 2}", "trains 4", "quit"]
        put("roadtest.txt", rt)
    else:
        put("build_control.txt", L)
    findings = catchment_findings(layout) if a.freight_station else []
    print(f"city A{'' if a.freight_station else ' control (no freight station)'}: {outdir}: {sum(l.startswith('netline') for l in L)} netline "
          f"({sum(l.startswith(f'netline {RAIL} ') for l in L)} rail, {sum(l.startswith(f'netline {LIGHT} ') for l in L)} light rail), "
          f"{sum(l.startswith('powerline') for l in L)} powerline, {len(zoned)} zonerect, {len(planned)} placelot ({sum(p[0] in STATION_KINDS for p in planned)} stations); "
          f"zoned cells R {cells['R']} C {cells['C']} I {cells['I']}; rated power {layout['capacity']['power']}, water {layout['capacity']['water']}"
          + (f"; catchment findings: {findings}" if findings else ""))
    return 0


def netconn_rects(lots):
    """The netconn rectangles: each station with a cell around it (the track pieces beyond a light-rail station's short ends)."""
    out = []
    for kind, x, z, f, _, _ in STATIONS:
        x0, z0, x1, z1 = station_rect(lots[kind]["size"], x, z, f)
        out.append([x0 - 1, z0 - 2, x1 + 1, z1 + 2])
    return out


def network_lines(L):
    """[type, x0, z0, x1, z1] of every netline but pipes (an avenue's second lane: z - 1 east-west, x - 1 north-south)."""
    out = []
    for line in L:
        w = line.split("#")[0].split()
        if w and w[0] == "netline" and int(w[1]) != B.PIPE:
            t, x0, z0, x1, z1 = (int(v) for v in w[1:6])
            out.append([t, min(x0, x1), min(z0, z1), max(x0, x1), max(z0, z1)])
            if t == B.AVENUE:
                out.append([t, min(x0, x1) - (z0 != z1), min(z0, z1) - (z0 == z1), max(x0, x1) - (z0 != z1), max(z0, z1) - (z0 == z1)])
    return out


def catchment_findings(layout, net_lines=None, stats=None):
    """What stops a commuter or a freight load using a station, by the game's own reach (the constants above); [] when nothing does.

    Walking catchment: the walkable cells (road, street, avenue) within WALK_STEPS steps of a walkable cell beside the station; it
    reaches the zone cells within LOT_DEPTH of it (the lots that front those cells). A home end reaches >= MIN_CELLS home cells and no
    job lot (shop, industry, civic, plant); a job end reaches >= MIN_CELLS shop or industrial cells. Each mode's home and job ends pair
    up, and every pair's catchments lie more than MIN_PAIR street cells apart (nearer, walking beats the ride). A station the layout
    gives no end serves whichever end it qualifies for, or none (a finding). Freight: no industrial cell beside rail, and each
    industrial zone's cheapest truck trip to a freight station plus the train to a rail edge cell costs less than its cheapest truck
    trip to a road exit (an edge cell of a road, street or avenue)."""
    nets = collections.defaultdict(set)
    for t, x0, z0, x1, z1 in (net_lines if net_lines is not None else layout["networks"]):
        for x in range(x0, x1 + 1):
            for z in range(z0, z1 + 1):
                nets[(x, z)].add(t)
    walk = {c for c, t in nets.items() if t & {B.ROAD, B.STREET, B.AVENUE}}
    zone = {}
    for kind, _, x0, z0, x1, z1 in layout["zonerects"]:
        for x in range(x0, x1 + 1):
            for z in range(z0, z1 + 1):
                zone[(x, z)] = kind
    jobs = {(x, z) for p in layout["planned"] if p[0] in JOB_LOTS for x in range(p[3], p[5] + 1) for z in range(p[4], p[6] + 1)}
    nb = lambda c: [(c[0] + 1, c[1]), (c[0] - 1, c[1]), (c[0], c[1] + 1), (c[0], c[1] - 1)]

    def ring(rect):
        x0, z0, x1, z1 = rect
        inside = {(x, z) for x in range(x0, x1 + 1) for z in range(z0, z1 + 1)}
        return {n for c in inside for n in nb(c)} - inside

    def catchment(rect):
        seen = {c: 0 for c in ring(rect) & walk}
        todo = collections.deque(seen)
        while todo:
            c = todo.popleft()
            if seen[c] < WALK_STEPS:
                for n in nb(c):
                    if n in walk and n not in seen:
                        seen[n] = seen[c] + 1
                        todo.append(n)
        return set(seen)

    def reach(cells):
        out = set()
        for x, z in cells:
            for dx in range(-LOT_DEPTH, LOT_DEPTH + 1):
                for dz in range(-LOT_DEPTH + abs(dx), LOT_DEPTH - abs(dx) + 1):
                    out.add((x + dx, z + dz))
        return out

    def walk_distance(a, b):
        seen = {c: 0 for c in a}
        todo = collections.deque(a)
        while todo:
            c = todo.popleft()
            if c in b:
                return seen[c]
            for n in nb(c):
                if n in walk and n not in seen:
                    seen[n] = seen[c] + 1
                    todo.append(n)
        return None

    stations = [(s["kind"], s["cells"], s.get("end")) for s in layout["rail"]["stations"] if s["kind"] != "freight"]
    stations += [("bus", [x, z, x, z], b.get("end")) for x, z, b in [(b["at"][0], b["at"][1], b) for b in layout.get("bus_stops", [])]]
    if not layout.get("bus_stops"):
        stations += [("bus", p[3:7], None) for p in layout["planned"] if p[0] == "bus"]
    findings, ends = [], collections.defaultdict(lambda: {"home": [], "job": []})
    for kind, rect, end in stations:
        mode = {"passenger": "train", "bus": "bus"}.get(kind, kind)
        c = catchment(tuple(rect))
        r = reach(c)
        homes = sum(1 for p in r if zone.get(p) == "R")
        work = sum(1 for p in r if zone.get(p) in ("C", "I"))
        job_lots = sorted(p for p in r if zone.get(p) in ("C", "I") or p in jobs)
        as_home, as_job = homes >= MIN_CELLS and not job_lots, work >= MIN_CELLS
        label = f"{kind} {rect[0]},{rect[1]}"
        if stats is not None:
            stats.append(f"{label} ({end or 'no end given'}): catchment {len(c)} walk cells, {homes} home cells, {len(job_lots)} job-lot cells, {work} shop / industrial cells")
        if end == "home" and not as_home:
            findings.append(f"{label}: home end reaches {homes} home cells and {len(job_lots)} job-lot cells (needs >= {MIN_CELLS} and 0)")
        elif end == "job" and not as_job:
            findings.append(f"{label}: job end reaches {work} shop / industrial cells (needs >= {MIN_CELLS})")
        elif end is None and not (as_home or as_job):
            findings.append(f"{label}: serves neither end ({homes} home cells, {len(job_lots)} job-lot cells, {work} shop / industrial cells)")
        got = end or ("home" if as_home else "job" if as_job else None)
        if got:
            ends[mode][got].append((label, c))
    for mode, e in sorted(ends.items()):
        if not e["home"] or not e["job"]:
            findings.append(f"{mode}: no {'home' if not e['home'] else 'job'} end")
        for hl, hc in e["home"]:
            for jl, jc in e["job"]:
                dist = walk_distance(hc, jc)
                if stats is not None:
                    stats.append(f"{mode}: {hl} to {jl}: {dist} street cells")
                if dist is not None and dist <= MIN_PAIR:
                    findings.append(f"{mode}: {hl} and {jl} catchments {dist} street cells apart (needs > {MIN_PAIR}: walking beats the ride)")
    findings += freight_findings(layout, nets, zone, nb, stats)
    return findings


def freight_findings(layout, nets, zone, nb, stats=None):
    import heapq
    rail = {c for c, t in nets.items() if RAIL in t}
    ind = {c for c, k in zone.items() if k == "I"}
    out = [f"industrial cell {c[0]},{c[1]} beside rail" for c in sorted(c for c in ind if any(n in rail for n in nb(c)))][:5]
    cost = lambda c: min((TRUCK[t] for t in nets.get(c, ()) if t in TRUCK), default=None)
    edge = lambda c: c[0] in (0, 127) or c[1] in (0, 127)

    def dijkstra(sources, step, ok):
        dist = dict(sources)
        heap = [(d, c) for c, d in sources.items()]
        heapq.heapify(heap)
        while heap:
            d, c = heapq.heappop(heap)
            if d > dist[c]:
                continue
            for n in nb(c):
                if ok(n):
                    nd = d + step(n)
                    if nd < dist.get(n, 1e9):
                        dist[n] = nd
                        heapq.heappush(heap, (nd, n))
        return dist

    road = lambda c: cost(c) is not None
    exits = dijkstra({c: 0.0 for c in nets if road(c) and edge(c)}, cost, road)     # truck minutes to the nearest road exit
    freight = [s for s in layout["rail"]["stations"] if s["kind"] == "freight"]
    if not freight:
        return out
    to_edge = dijkstra({c: 0.0 for c in rail if edge(c)}, lambda c: FREIGHT_TRAIN, lambda c: c in rail)   # train minutes to a rail edge cell
    src = {}
    for s in freight:
        x0, z0, x1, z1 = s["cells"]
        inside = {(x, z) for x in range(x0, x1 + 1) for z in range(z0, z1 + 1)}
        around = {n for c in inside for n in nb(c)} - inside
        train = min((to_edge[c] for c in around if c in to_edge), default=None)
        if train is None:
            out.append(f"freight station {x0},{z0}: no rail to an edge cell")
            continue
        for c in around:
            if road(c):
                src[c] = min(src.get(c, 1e9), train)
    via_station = dijkstra(src, cost, road)       # truck to the station, then the train
    for kind, _, x0, z0, x1, z1 in layout["zonerects"]:
        if kind != "I":
            continue
        inside = {(x, z) for x in range(x0, x1 + 1) for z in range(z0, z1 + 1)}
        starts = [n for c in inside for n in nb(c) if road(n)]
        if not starts:
            continue
        s, r = min(via_station.get(c, 1e9) for c in starts), min(exits.get(c, 1e9) for c in starts)
        if stats is not None:
            stats.append(f"industry {x0},{z0}..{x1},{z1}: freight station {s:.2f} min, road exit {r:.2f} min")
        if s >= r:
            out.append(f"industry {x0},{z0}..{x1},{z1}: freight station {s:.2f} min, road exit {r:.2f} min")
    return out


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
         "# --- stations: each beside (passenger, freight) or on (light rail, monorail) its line with a road in front; first every fit (-2) around it ---",
         f"netline {B.ROAD} 54 16 54 26   # the passenger station's road (east of the rail at x 50)", f"netline {B.ROAD} 12 6 20 6   # the second's (north of the rail at z 10)",
         f"netline {B.ROAD} 12 73 20 73   # the freight station's (south of the loop)", f"netline {B.ROAD} 76 11 84 11   # the light-rail station's (south of its line)",
         f"netline {B.ROAD} 76 51 84 51   # the monorail station's (south of its line)"]
    for kind, x, z, facing, area, what in PROBE_STATIONS:
        r = station_rect(pick_rail(ex, kind)["size"], x, z, facing)
        L += [f"placelot {p(kind)} {area[0]} {area[1]} -2 {area[2]} {area[3]}   # {kind}: every fit around it (none whose cells cover the line{' except along it' if what == 'on' else ''})",
              f"placelot {p(kind)} {x} {z} {facing}   # {kind}: expect placed 1 rect {r[0]},{r[1]}..{r[2]},{r[3]} ({'on the line' if what == 'on' else 'rail ' + what}, road {FACE[facing]})"]
    L += ["netcells 49 18 55 23", "netcells 13 5 17 11", "netcells 12 69 18 74", "netcells 77 9 83 12", "netcells 77 49 83 52", "netconn 77 8 83 12", "netconn 77 48 83 52", "netconn 48 17 52 24", "trains 8", "citystate probe0",
          "# --- a year simulated, then the reports ---", "simspeed 2", "frames 60", "simdays 365 730000", "citystate probe1", "decline", "fires", "modesplit probe",
          "trains 8", "freightprobe 12 69 18 74", "freightprobe 49 18 55 23", "netconn 77 8 83 12", "netconn 77 48 83 52", "netends 20", "quit"]
    first = next(i for i, l in enumerate(L) if l.startswith("placelot"))
    L.insert(first, "frames 2   # deliver the probe lines' insert messages before any station is placed (see city_a)")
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
    c.add_argument("--connect", default="S,E", help="S,E: the outer avenues (x 2, z 2) run on to the south / east edge (neighbour connections); unlike D1's city, the avenues at x 64 and z 64 stop at the closing road so road freight must cross the city (OCB-D2 redesign 1)")
    c.add_argument("--years", type=int, default=5, help="game years of one growth chunk (grow.txt)")
    c.add_argument("--plants", type=int, default=1); c.add_argument("--wte", type=int, default=1)
    c.add_argument("--pumps", type=int, default=16); c.add_argument("--buses", type=int, default=4, help="bus stops in the east strip (few)")
    for name, default in (("plant", "HydrogenPowerPlant"), ("pump", "WaterPumpingStation_1F49"), ("elementary", "larger_elementary"),
                          ("high", "large-high-school"), ("health", "LargeMedicalCenter"), ("police", "DeluxePrecinct"), ("fire", "4engineStationHouse"), ("park", "Plaza3")):
        c.add_argument("--" + name, default=default, help="exemplar name fragment")
    r = sub.add_parser("probe"); r.add_argument("out"); r.add_argument("exemplars"); r.add_argument("--city", default=None)
    m = sub.add_parser("catchments", help="catchment_findings of a generated city: BUILD.txt LAYOUT.json (exit 1 on a finding)")
    m.add_argument("build"); m.add_argument("layout"); m.add_argument("-v", action="store_true", help="every station's numbers too")
    k = sub.add_parser("check"); k.add_argument("exemplars"); k.add_argument("mods"); k.add_argument("scripts", nargs="+"); k.add_argument("--growth", action="store_true")
    a = ap.parse_args()
    if a.cmd == "check":
        return B.check(json.load(open(a.exemplars)), a.mods, a.scripts, REGION, a.growth)
    if a.cmd == "catchments":
        stats = [] if a.v else None
        found = catchment_findings(json.load(open(a.layout)), network_lines(open(a.build).read().splitlines()), stats)
        print("\n".join((stats or []) + [f"finding: {f}" for f in found]) or "catchments: ok")
        return 1 if found else 0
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
