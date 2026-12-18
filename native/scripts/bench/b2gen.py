#!/usr/bin/env python3
"""OCB-B2 benchmark city generator: one grown 128x128 district (slice 1), or a tile of districts (slice 2: 2x2 = 256x256).

  b2gen.py sandbox DIR --size medium|large|512|huge-n|... [--fast]   DIR/{mods.conf, SimCity 4/Regions/<region>/{config.bmp,region.ini}}
  b2gen.py district OUTDIR EXEMPLARS.json [options] OUTDIR/{build.txt, grow.txt, layout.json, roadtest.txt}
  b2gen.py tile OUTDIR EXEMPLARS.json [--districts 2x2] [--relief LIST] [options]   the same four files for a tile of districts
  b2gen.py caps OUT.txt [--size medium] [--days 31]       a read-only script: demandcaps on an opened city, before and after DAYS
  b2gen.py check EXEMPLARS.json MODS.conf SCRIPT... [--size 512] [--growth]   the mods / cheat check (exit 1 on a finding)

The city is grown by the simulator: the scripts only lay networks, zone, and plop civic lots (zone type 15). Mods are the
literal list of DECISIONS 2026-12-17: unlimitedmoney; hugecities only on the 512 sizes (512, huge-n); fastcheetah (amount 10) only while growing.
With no options `district` writes layout revision 8 (the revisions' history and measurements: REPORT_B2.md).

District (world cells; W = the district's origin, 0 on a medium tile). One cell of margin keeps every drag off the city
edge (no neighbour connections); the district owns its west and north avenues and closes its east and south edges:
  axis: 0 margin | 1-2 avenue | 3..62 quarter | 63-64 avenue | 65..124 quarter | 125 closing road | 126 power line | 127 margin
A quarter interior is 60x60. Across (x): west strip, N blocks with streets between, east strip (strips hold bus stops,
subway stations, playgrounds, power poles and pumps; the cell column beside an avenue is the transit column). Down (z):
a civic/utility band, a street, then block rows with streets between (the industrial quarter has its band at the south,
beside the closing road, with the plants in the south-east corner).
  residential "6x6" (NW, SW): blocks 6 wide x 6 deep = two rows of lots 3 deep; 8x8 blocks per quarter, band 4
  residential "6x8" (NE):     blocks 6 wide x 8 deep = two rows of lots 4 deep; 8x6 blocks per quarter, band 6
  industrial (SE):            blocks 8x8, 6x6 blocks per quarter (the zone developer's SimpleParcellize lays its own street
                              inside any industrial rectangle 9 or more cells long, ZoneDeveloper.cpp), band 6
Zones: high density (3, 6, 9). Commercial: the two block columns beside each north-south avenue and the block row beside
the east-west avenue; industrial: the SE quarter and the two southern block rows of NE; the rest residential. A block is
zoned as its two back-to-back rows (an industrial block whole), less one corner cell for a bus stop or, on a subway
tube, a subway station (walking costs 0.27 minutes a cell: a stop is used only within a few cells of both ends).
Civic: four central blocks of each residential quarter hold the school, high school, hospital, police, fire station
and four plazas (one block of the industrial quarter: police and fire); a Farmer's Market (demand-cap relief) stands in
the free south half of one hospital block. Utilities: nuclear plants and a waste-to-energy plant in the industrial
band; pumps on the pipe rows of the west quarters (a pump feeds a pipe network only through a pipe in its own cell),
both row ends on a trunk; power poles down the east strips, a power line along a band deeper than four cells.
Order of drags: see drags(). roadtest.txt lays the avenue pattern in miniature on an empty medium tile (b2run.sh roadtest).

Tile (slice 2 plan revision 2): districts at origins 128 apart, named D<column><row> (D00, D10, D01, D11; quarters D00-NW...).
  axis of a 2x2 tile: 0 margin | 1-2, 63-64 avenues | 125 road | 126 power line | 127-128 | 129-130, 191-192 avenues | 253 road | 254 | 255
All six lines of an axis run the tile's full length (cells 1..253), so every meeting is a full crossing; a district's
streets end on its own arterial lanes as in a single district. Each district keeps its plants, pole lines, pumps and pipes
(no pipe crosses a seam); the pole lines are joined by one power line across each 126-128 strip (one grid) and the subway
tubes under the transit columns / rows continue across the strips. No Farmer's Market: the demand-cap relief is city-wide,
--relief NAME[@DISTRICT],... (reward buildings, property 0x27812840), each in the industrial quarter of its district: a
lot too deep for the utility band takes the quarter's civic block (police and fire then stand in the band, west of the
plants), any other lot stands in the band; no zoned cell is given up, and a lot that fits neither stops the generator.
The tile's roadtest.txt lays, at the real cells of an empty large tile, every arterial, the streets of the quarter of each
district nearest the tile's centre, every power line and subway tube and their joins across the strips.

Layout revision 2 of the tile (all off by default, so revision 1's files come out unchanged):
  --size large-n   a region with neighbours: the large tile at region cell (2,2) between eight empty medium tiles, two along
                   each side (NEIGHBOURS), so each side's avenues face two distinct cities.
  --size medium-n  the same for one district (`district --size medium-n`): the medium tile at region cell (3,3) between four empty medium
                   tiles, one on each side (NEIGHBOURS), so S and E face two distinct cities. `district` takes --connect, --relief and
                   --relief-blocks as `tile` does, with one district: D00 (NAME or NAME@D00; with either relief option no Farmer's Market
                   unless --market-in says so), and --demandcaps 1 (a tile's default). With none of them its files are revision 8's.
  --size huge-n    the 512 tile (`tile --districts 4x4`) at region cell (4,4) of a 16-cell region between sixteen empty medium tiles,
                   four along each side (one per 128 of edge): 8 distinct cities on S and E, 32 connection cells; mods list adds hugecities.
  --relief-modulo 2  slice 3: each --relief / --relief-blocks item NAME@Dxy applies to every district whose x and y are congruent to
                   Dxy's modulo 2, so a 4x4 tile takes the 256 relief set once per 2x2 block (4 copies of each reward: the original's
                   one-per-city rewards repeat; `placelot` does not enforce it, Russell 2026-12-18). Without --relief-modulo (0) a
                   fragment named twice is still refused.
  --connect S,E    the avenues run on to the tile's south / east edge (cell 255) and end there: each makes a neighbour connection
                   per lane (16 on a 2x2 tile, 4 distinct cities). In DemandSimulator.cpp EvaluateConnectionUtilization the
                   distinct cities across avenue connections feed Commercial Connections 0x3800 (CO$$, CO$$$ caps) with 20,000 x
                   log2(cities), and the freight trips arriving at the connections feed Industrial Connections 0x4800 (I-D,
                   I-M, I-HT caps) with 20 each; freight trips can end nowhere else on this tile (TrafficSimulator.cpp: border
                   cells and seaports), so without connections every industrial lot's trip length is "failed" and its tract
                   takes the trip-length curve's -15 instead of +8..+15 (industrial developers, property 0x87cd6347).
                   North and west cannot connect: the 1-2 avenues run along those edges (a one-cell avenue stub, refused).
  --relief-blocks  reward lots in a window of industrial blocks (Quarter.window): the window's blocks are not zoned and the
                   streets between them are not laid; the streets around it stay. AreaControlTower+RadioStation@D01 opens
                   3x2 blocks of D01-SE at block 1,1: the 20x9 tower (I-M cap 100,000) on the window's north and west streets,
                   the 2x2 station (I-M and R$$ 9,000) in its south-east corner. The Army Base (12x12, I-M 100,000) would fit
                   2x2 blocks, but its lot allows zone types 10 and 15 (military), so `check` refuses it as not a plopped lot.

Layout revision 3 of the tile (all off by default, so revision 2's files come out unchanged; REPORT_B2 "Desirability investigation"):
  --funding max    build.txt runs `funding max` right after establish and again before the save (a department the first
                   building of its kind creates, e.g. sanitation, exists only then): every budget department at its maximum
                   allowed funding, its buildings too (DECISIONS 2026-12-17; bench-f2-caps2 binary). Health and education
                   120% (Residential simulator (25, 120)): a school's or hospital's effective capacity is capacity x the
                   efficiency curve (0, 0, 100, 100, 120, 110) = 1.1 x capacity, and education's coverage radius x 1.1;
                   sanitation 120% makes the waste-to-energy and recycling efficiency 110% (Utilities 0x6911e2df). The build's
                   and every chunk's end reports add `funding report` and `landfill` (with last month's garbage figures).
  --utility-centre W,R  the district's waste-to-energy plants (W, at most 3; --wte is then ignored) and recycling centres (R, at
                   most 5) stand in two industrial blocks next to the industrial quarter's centre instead of the band beside
                   the closing road (revision 2: 9 cells from the seam; a plant's air reaches 250 over 20 cells): blocks (2,3)
                   and (2,4) are not zoned (Quarter.utility), their streets stay. Block (2,3) takes the plants in its north-west,
                   north-east and south-west corners and a recycling centre in its south-east corner; block (2,4) takes four
                   recycling centres on its north and south streets. Every lot is 20 or more cells from the quarter's edges.
                   The nuclear plants stay in the band (air 10 over 4 cells).
  --more-civic     more hospitals and elementary schools (revision 2: hospitals served 1,100-7,200 each, two elementary
                   schools overloaded): a Large Medical Center in the free south rows of every residential hospital block;
                   in the 6x6 quarters (the densest housing) one more civic block, south of the hospital block (Quarter.civic2,
                   not zoned), with an elementary school and a medical centre; in the 6x8 quarter an elementary school and a
                   medical centre in the free south rows of the school block and of the hospital block; with --utility-centre
                   one of each in the middle rows of block (2,4): 10 medical centres and 8 elementary schools per district
                   instead of 3 and 3.
"""
import argparse
import json
import math
import os
import struct
import sys

ROAD, STREET, PIPE, AVENUE, SUBWAY = 0, 3, 4, 6, 7
R_HIGH, C_HIGH, I_HIGH = 3, 6, 9
CCOLS, IROWS, IROWS_IN = 2, 2, ("NE",)     # commercial block columns beside an avenue; industrial southern block rows, and where
REGIONS = {"medium": ("OCB B2", 8, (0x00, 0xFF, 0x00), (2, 2)),      # config.bmp side, tile colour (r, g, b), city cell to open
           "large": ("OCB B2 256", 8, (0x00, 0x00, 0xFF), (4, 4)),   # blue = a 4x4-pixel tile (Region.cpp ParseCityLocations): four large tiles
           "large-n": ("OCB B2 256 N", 8, None, (2, 2)),             # NEIGHBOURS: our large tile at (2,2) between eight empty medium ones
           "medium-n": ("OCB B2 N", 8, None, (3, 3)),                # NEIGHBOURS: our medium tile at (3,3) between four empty medium ones
           "huge-n": ("OCB B2 512 N", 16, None, (4, 4)),             # NEIGHBOURS: our 512 tile at (4,4) between sixteen empty medium ones
           "512": ("OCB B2 512", 32, (0xFF, 0xFF, 0x00), (8, 8))}
HUGE = ("512", "huge-n")      # the sizes whose city needs the built-in `hugecities` mod (512x512 Cities)
# Painted squares of a region whose colour is None (x, z, side in region cells; config.bmp pixel = region cell, black = no city).
# "large-n" (slice 2 layout revision 2): two medium (128) tiles along each side of the large tile, so each side's arterials
# reach two distinct empty neighbour cities (an avenue's two lanes must face one city: NetworkToolSolve.cpp
# AttemptNeighborConnections' sameCity, and the lanes at 63-64 and 191-192 lie inside one medium tile). Symmetric, so the
# bitmap's row order cannot put the south and east neighbours elsewhere; the corners stay black (no city).
# "huge-n" (slice 3): the same for the 512 tile (a yellow 8x8-pixel square in a 16-pixel config.bmp, centred: region cells 4..11), four
# medium tiles along each side, one per 128 of edge, so each district's two avenues face one neighbour city per side: 8 distinct
# cities on the south and east edges. The bitmap is symmetric (flipped or not it is the same) and the corners stay black.
# "medium-n" (the 128x128 district with --connect): the medium tile at (3,3) between four empty medium tiles, one on each side; both
# lanes of each avenue (x or z 1-2 and 63-64, inside one 64-cell region cell pair) face that one city, so S and E make two distinct
# neighbour cities (the 2x2 tile's four are the most a 128 tile can have: a side's lanes at 63-64 straddle two region cells).
NEIGHBOURS = {"large-n": [(2, 2, 4)] + [(x, z, 2) for x, z in ((2, 0), (4, 0), (2, 6), (4, 6), (0, 2), (0, 4), (6, 2), (6, 4))],
              "medium-n": [(3, 3, 2)] + [(x, z, 2) for x, z in ((3, 1), (3, 5), (1, 3), (5, 3))],
              "huge-n": [(4, 4, 8)] + [(x, z, 2) for k in (4, 6, 8, 10) for x, z in ((k, 2), (k, 12), (2, k), (12, k))]}
DISTRICT_OFF = {"connect": "", "relief": "", "relief_blocks": "", "demandcaps": 0, "size": "medium"}   # `district` options left out of layout.json at their defaults (the no-option file is unchanged)
REV3 = ("funding", "utility_centre", "more_civic", "relief_modulo", "taxes")   # layout revision 3's options (and slice 3's --relief-modulo): left out of layout.json while off (revision 2's file unchanged)
GARBAGE = {"wte": 50000, "recycling": 25000}   # monthly waste-to-energy capacity 0x48ebd0b1, recycling residents 0x68ed1736 (b2exemplars garbage)
SQUARE = {1: (0xFF, 0x00, 0x00), 2: (0x00, 0xFF, 0x00), 4: (0x00, 0x00, 0xFF), 8: (0xFF, 0xFF, 0x00)}   # red small, green medium, blue large, yellow huge


def tax_lines(spec):
    """--taxes R=8.0[,C=...,I=...] (or all=RATE): the `taxes FAMILY RATE` script lines (percent, tenths as the budget window's spinner)."""
    lines = []
    for part in (spec.split(",") if spec else []):
        family, _, rate = part.partition("=")
        if family not in ("R", "C", "I", "all") or not 0.0 <= float(rate) <= 100.0:
            raise SystemExit(f"--taxes {spec!r}: expected R=RATE,C=RATE,I=RATE (or all=RATE), percent 0-100")
        lines.append(f"taxes {family} {float(rate):.1f}")
    return lines


def region_city_at(size, x, z):
    """The painted square (x, z, side) holding region cell (x, z) of a NEIGHBOURS region, or None."""
    return next((s for s in (NEIGHBOURS[size] if REGIONS[size][2] is None else []) if s[0] <= x < s[0] + s[2] and s[1] <= z < s[1] + s[2]), None)
OPEN = ["wait-region 6000", "move 512 384", "wait 500", "open-city @{0},{1}", "wait-city 60000", "expect-city", "advisorpopups 0"]


def sandbox(root, size, fast):
    name, side, colour, _ = REGIONS[size]
    region = os.path.join(root, "SimCity 4", "Regions", name)
    os.makedirs(region, exist_ok=True)
    os.makedirs(os.path.join(root, "SimCity 4", "Plugins"), exist_ok=True)
    stride = (side * 3 + 3) & ~3                      # 24-bit bottom-up BMP, as gen.py's config_bmp
    pixel = lambda x, z: colour if colour else SQUARE[region_city_at(size, x, z)[2]] if region_city_at(size, x, z) else (0, 0, 0)
    data = b"".join(b"".join(bytes(pixel(x, z)[::-1]) for x in range(side)) + b"\0" * (stride - side * 3) for z in reversed(range(side)))
    with open(os.path.join(region, "config.bmp"), "wb") as f:
        f.write(b"BM" + struct.pack("<IHHI", 54 + len(data), 0, 0, 54) +
                struct.pack("<IiiHHIIiiII", 40, side, side, 1, 24, 0, len(data), 2835, 2835, 0, 0) + data)
    with open(os.path.join(region, "region.ini"), "w") as f:
        f.write(f"[Regional Settings]\nName={name}\nTerrain type=0\nWater Min=60\nWater Max=100\n")
    mods = ["unlimitedmoney=1"] + (["hugecities=1"] if size in HUGE else []) + (["fastcheetah=1", "fastcheetah.amount=10"] if fast else [])
    with open(os.path.join(root, "mods.conf"), "w") as f:      # NativeMods.cpp ChoicesPath: the documents folder itself
        f.write("\n".join(mods) + "\n")
    print(f"sandbox: {region}; mods.conf: {' '.join(mods)}")


def allowed_mods(size="medium", growth=False):
    """The agreed mods.conf keys (DECISIONS 2026-12-17); b2check.py judges with the same list."""
    return {"unlimitedmoney"} | ({"hugecities"} if size in HUGE else set()) | ({"fastcheetah", "fastcheetah.amount"} if growth else set())


def drags(ew, ns):
    """The netline lines for east-west lines (type, z, x0, x1) and north-south lines (type, x, z0, z1): every east-west
    line first, whole, on empty land, then every north-south line, whole.

    Measured on flat land (REPORT_B2, REPORT_F2; avenues need the surface-water fix 1dbc79e6): a north-south drag may
    cross any number of east-west lines that are not adjacent to each other, with its ends free or on such a line; a
    drag that touches two adjacent parallel lines fails on the height smoothing (the road-pair arterials of revisions
    1 to 3 had to be cut and linked there). An avenue is one drag for both lanes, so no two lines here are adjacent."""
    for _, x, z0, z1 in ns:
        rows = sorted({z for _, z, x0, x1 in ew if x0 <= x <= x1 and z0 <= z <= z1})
        assert all(b - c > 1 for c, b in zip(rows, rows[1:])), f"the drag at x {x} would touch two adjacent east-west lines"
    return ([f"netline {t} {x0} {z} {x1} {z}   # east-west" for t, z, x0, x1 in ew] +
            [f"netline {t} {x} {z0} {x} {z1}   # north-south" for t, x, z0, z1 in ns])


def roadtest(outdir, a):
    """The district's skeleton in miniature: two avenues each way, a closing road, streets ending on them."""
    lo, mid, far = 10, 30, 50
    art = [(AVENUE, lo + 1, lo, far), (AVENUE, mid + 1, lo, far), (ROAD, far, lo, far)]   # each spans both lanes it meets
    streets = [(STREET, 20, lo + 1, mid), (STREET, 40, mid + 1, far)]
    L = [o.format(*a.city) for o in OPEN] + ["establish"] + drags(art + streets, art + streets)
    L += ["netcells 9 9 12 12", "netcells 29 29 32 32", "netcells 19 9 21 12", "terrainheights 9 9 13 13", "quit"]
    with open(os.path.join(outdir, "roadtest.txt"), "w") as f:
        f.write("\n".join(L) + "\n")
    return sum(l.startswith("netline") for l in L)


def pick(rows, fragment):
    found = [r for r in rows if fragment.lower() in r["name"].lower()]
    if not found:
        sys.exit(f"no exemplar named *{fragment}* among {[r['name'] for r in rows]}")
    return found[0]


def district_named(ds, where, tile):
    """The district an option's @DISTRICT suffix names. A tile's districts are D00, D10, ...; the single district of `district` is
    D00 (a suffix of D00 or none; any other is an error)."""
    return next((d for d in ds if d.name == ("" if not tile and where == "D00" else where)), None)


def repeated(ds, d, modulo):
    """The districts a relief item aimed at district d applies to: d alone, or with --relief-modulo N every district whose column and
    row are congruent to d's modulo N (a 512 tile's D00..D33 with 2: each 2x2 block of districts takes the 256 relief set)."""
    cell = lambda e: (e.ox // 128 % modulo, e.oz // 128 % modulo)
    return [e for e in ds if cell(e) == cell(d)] if modulo else [d]


def window_fit(size, q):
    """The fewest blocks of quarter q a lot of size [w, d] needs once the streets between them are dropped (a span of n blocks is
    n * side + n - 1 cells): (columns, rows, w, d) with w, d the lot's extent along x and z (turned when that takes fewer blocks)."""
    span = lambda cells, side: -(-(cells + 1) // (side + 1))
    w, d = size
    return min(((span(a, q.width), span(b, q.depth), a, b) for a, b in ((w, d), (d, w))), key=lambda f: (f[0] * f[1], f[2] != w))


class Quarter:
    def __init__(self, name, ix, iz, kind, width, nx, depth, nz, sw, se, band, band_south=False):
        self.__dict__.update(name=name, ix=ix, iz=iz, kind=kind, width=width, nx=nx, depth=depth, nz=nz, sw=sw, se=se,
                             band=band, band_south=band_south)
        assert sw + nx * width + nx - 1 + se == 60 and band + 1 + nz * depth + nz - 1 == 60, name
        first = iz if band_south else iz + band + 1
        self.block_x = [ix + sw + i * (width + 1) for i in range(nx)]
        self.block_z = [first + k * (depth + 1) for k in range(nz)]
        self.street_x = [x - 1 for x in self.block_x[1:]]                                   # north-south streets
        self.street_z = [z + depth for z in self.block_z] if band_south else [z - 1 for z in self.block_z]   # incl. the band street
        self.band_z = (first + nz * (depth + 1), iz + 59) if band_south else (iz, iz + band - 1)
        self.civic = {(nx // 2 - 1 + di, nz // 2 - 1 + dk) for di in (0, 1) for dk in (0, 1)} if kind == "R" else {(nx // 2, nz // 2)}
        self.utility = set()   # utility blocks (--utility-centre): not zoned, their streets stay
        self.civic2 = set()    # the 6x6 half's extra civic block (--more-civic): not zoned
        self.windows = []      # relief windows (--relief-blocks): [i0, k0, columns, rows, lot keys], blocks merged by dropping their inner streets

    def window(self, i0, k0, nc, nr):
        """Opens a window of nc x nr blocks at block (i0, k0): its blocks are not zoned and the streets between them are not laid
        (District.streets); the streets around it stay, so no other block loses its frontage. Returns its cell rectangle."""
        blocks = {(i, k) for i in range(i0, i0 + nc) for k in range(k0, k0 + nr)}
        taken = set().union(*[{(i, k) for i in range(w[0], w[0] + w[2]) for k in range(w[1], w[1] + w[3])} for w in self.windows]) if self.windows else set()
        assert 1 <= i0 and i0 + nc <= self.nx - 1 and 1 <= k0 and k0 + nr <= self.nz - (0 if self.band_south else 1), \
            f"window {nc}x{nr} at {i0},{k0} of {self.name}: a street must remain on every side"
        assert not blocks & (self.civic | taken | self.utility | self.civic2), f"window {nc}x{nr} at {i0},{k0} of {self.name} overlaps the civic block, a utility block or another window"
        self.windows.append([i0, k0, nc, nr, []])
        return self.block(i0, k0)[:2] + self.block(i0 + nc - 1, k0 + nr - 1)[2:]

    def in_window(self, i, k):
        return any(w[0] <= i < w[0] + w[2] and w[1] <= k < w[1] + w[3] for w in self.windows)

    def block(self, i, k):
        return self.block_x[i], self.block_z[k], self.block_x[i] + self.width - 1, self.block_z[k] + self.depth - 1


class District:
    """One 128x128 district at world origin (ox, oz): its quarters and streets, and (stamp) its zones, lots and utilities."""
    def __init__(self, ox, oz, name=""):
        east = dict(kind="R", width=6, nx=8, depth=8, nz=6, sw=2, se=3, band=6)     # the "6x8" half
        west = dict(kind="R", width=6, nx=8, depth=6, nz=8, sw=2, se=3, band=4)     # the "6x6" half
        self.ox, self.oz, self.name = ox, oz, name
        self.quarters = [Quarter("NW", ox + 3, oz + 3, **west), Quarter("SW", ox + 3, oz + 65, **west), Quarter("NE", ox + 65, oz + 3, **east),
                         Quarter("SE", ox + 65, oz + 65, kind="I", width=8, nx=6, depth=8, nz=6, sw=4, se=3, band=6, band_south=True)]
        for q in self.quarters:      # local: the quarter's place in its district (the options name it); name: unique in the tile
            q.local, q.name = q.name, (name + "-" if name else "") + q.name

    def streets(self, only=None):
        """East-west and north-south street lines: from the avenue lane beside the quarter to the avenue lane (or closing road) beyond it."""
        ew, ns = [], []
        for q in self.quarters:
            if only not in (None, q):
                continue
            x0, x1 = (self.ox + 2, self.ox + 63) if q.ix < self.ox + 63 else (self.ox + 64, self.ox + 125)
            north, south = (self.oz + 2, self.oz + 63) if q.iz < self.oz + 63 else (self.oz + 64, self.oz + 125)
            z0, z1 = (north, q.street_z[-1]) if q.band_south else (q.street_z[0], south)
            e, n = [(STREET, z, x0, x1) for z in q.street_z], [(STREET, x, z0, z1) for x in q.street_x]
            for i0, k0, nc, nr, _ in q.windows:      # the streets inside a window: each line cut between the window's bounding streets
                north_of = lambda k: q.block_z[k] - 1          # the street (or band street) north of block row k
                west, east = q.street_x[i0 - 1], q.street_x[i0 + nc - 1]
                top, bottom = north_of(k0), north_of(k0 + nr) if k0 + nr < q.nz else q.block_z[-1] + q.depth
                cut = lambda lines, inner, a, b: [piece for t, c, lo, hi in lines for piece in
                                                  ([(t, c, lo, a), (t, c, b, hi)] if inner(c) else [(t, c, lo, hi)]) if piece[2] < piece[3]]
                e = cut(e, lambda z: top < z < bottom, west, east)
                n = cut(n, lambda x: west < x < east, top, bottom)
            ew, ns = ew + e, ns + n
        return ew, ns

    def stamp(self, L, lots, a, relief=()):
        """Appends the district's zones, placed lots, subway tubes, pipes and power lines to L (its roads are laid before, with
        every other district's: drags()). relief: keys of lots, reward buildings for this district's industrial quarter."""
        ox, oz, quarters, used = self.ox, self.oz, self.quarters, set()
        spare = oz + 126
        # ---- zones -------------------------------------------------------------------------------------------------------
        zoned, stops = [], []
        tube_x, tube_z = {q.ix for q in quarters} | {q.ix + 30 for q in quarters if q.kind == "R"}, {q.iz for q in quarters}
        def zone(kind, q, x0, z0, x1, z1):
            zoned.append([kind, q.name, x0, z0, x1, z1])
            L.append(f"zonerect {dict(R=R_HIGH, C=C_HIGH, I=I_HIGH)[kind]} {x0} {z0} {x1} {z1}")
        def block_kind(q, i, k):       # industrial rows first, then the commercial columns and row beside the avenues
            if q.kind == "I" or (q.local in IROWS_IN and k >= q.nz - IROWS):
                return "I"
            return "C" if i < CCOLS or i >= q.nx - CCOLS or k == q.nz - 1 else "R"
        for q in quarters:
            for k in range(q.nz):
                for i in range(q.nx):
                    if (i, k) in q.civic or (i, k) in q.utility or (i, k) in q.civic2 or q.in_window(i, k):
                        continue
                    x0, z0, x1, z1 = q.block(i, k)
                    kind = block_kind(q, i, k)
                    half = q.depth if kind == "I" else q.depth // 2
                    # the stop's corner cell stays unzoned; the cells behind it front the north-south street
                    sx = x1 if i == 0 else x0             # block column 0 has the strip, not a street, on its west side
                    stops.append(("subway" if (sx in tube_x or z0 in tube_z) and (i + k) % 2 == 0 else "bus", q, sx, z0))
                    zone(kind, q, x0 + (sx == x0), z0, x1 - (sx == x1), z0 + half - 1)
                    zone(kind, q, sx, z0 + 1, sx, z0 + half - 1)
                    if kind != "I":
                        zone(kind, q, x0, z0 + half, x1, z1)

        # ---- civic lots, utilities, transit (plopped: zone type 15 lots only) -------------------------------------------------
        planned = []
        def plop(what, q, x0, z0, x1, z1, pin=False):
            cells = {(x, z) for x in range(x0, x1 + 1) for z in range(z0, z1 + 1)}
            if (x0, z0) == (x1, z1) and cells & used:
                return False                       # a single-cell lot whose cell is taken: skipped
            if (x0, z0) == (x1, z1):
                used.update(cells)
            planned.append([what, q.name, lots[what]["lot"], x0, z0, x1, z1])
            # placelot searches the rectangle for the lot's centre cell, any facing; a lot's first cell is its centre less
            # (side - 1) // 2 (slice 1's build log: the plants stand a cell west of their rectangle). pin: only the centre
            # of the footprint x0..x1, z0..z1 is searched, so the lot cannot slide into the free band beside it.
            at = (x0 + (x1 - x0) // 2, z0 + (z1 - z0) // 2) * 2 if pin else (x0, z0, x1, z1)
            L.append(f"placelot {lots[what]['lot']} {at[0]} {at[1]} -1 {at[2]} {at[3]}   # {what} {q.name}")
            return True
        pump_cells, pump_qs = [], [q for q in quarters if q.local in a.pumps_in.split(",")]
        assert pump_qs and len({q.ix for q in pump_qs}) == 1, "the pump quarters share one trunk column"
        for q in quarters:
            blocks = sorted(q.civic, key=lambda b: (b[1], b[0]))
            if q.kind == "R":
                for what, b in (("elementary", 0), ("police", 0), ("high", 1), ("health", 2), ("fire", 2), ("park", 3), ("park", 3), ("park", 3), ("park", 3)):
                    plop(what, q, *q.block(*blocks[b]))
                if q.local == a.market_in:
                    # demand-cap relief (revision 8): revision 7's abandoned homes are R$$ (101 of 102), whose demand cap parks and
                    # reward buildings raise (0x27812840: the market 150,000 R$$ and 20,000 R$; a Plaza3 9,000). The hospital
                    # and the fire station take the first three rows of their block (build log: rows 36..38 in NW), so the
                    # market stands in the south-west corner of that block, on the block's south street; the park effect (75
                    # over 27 cells) covers the quarter with the most abandoned homes (NW: 49). No zoned cell is given up.
                    (w, d), (x0, _, _, z1) = lots["market"]["size"], q.block(*blocks[2])
                    assert w <= q.width and d <= q.depth - 3, "the market does not fit south of the hospital"
                    plop("market", q, x0, z1 - d + 1, x0 + w - 1, z1)
                if a.more_civic:
                    # layout revision 3: the free rows of the civic blocks (the build places the hospital and the fire station in the
                    # first three rows of their block, the school and police station or the high school in the first four). Each lot
                    # is pinned on its exact footprint: a medical centre turned 3 wide (its unturned 4x3 would reach the street),
                    # an elementary school 3x4 as placed.
                    assert not a.market_in and q.width == 6 and lots["health"]["size"] == [4, 3] and lots["elementary"]["size"] == [3, 4], \
                        "--more-civic: 6-wide blocks, a 4x3 medical centre and a 3x4 elementary school, no market"
                    x0, z0, x1, z1 = q.block(*blocks[2])
                    if q.depth - 3 >= 4:
                        plop("elementary", q, x0, z1 - 3, x0 + 2, z1, pin=True)
                        plop("health", q, x0 + 3, z1 - 3, x1, z1, pin=True)
                    elif q.depth - 3 >= 3:
                        plop("health", q, x0, z0 + 3, x0 + 3, z0 + 5, pin=True)
                    x0, z0, x1, z1 = q.block(*blocks[0])
                    if q.depth - 4 >= 4:                       # the 6x8 half: below the school and the police station
                        plop("elementary", q, x0, z0 + 4, x0 + 2, z0 + 7, pin=True)
                        plop("health", q, x0 + 3, z0 + 4, x1, z0 + 7, pin=True)
                    for i, k in sorted(q.civic2):              # the 6x6 half: the extra civic block's first four rows
                        x0, z0, x1, z1 = q.block(i, k)
                        plop("elementary", q, x0, z0, x0 + 2, z0 + 3, pin=True)
                        plop("health", q, x0 + 3, z0, x1, z0 + 3, pin=True)
            else:
                # city-wide relief (slice 2): a reward lot too deep for the band (the Zoo, 8x8) takes the whole civic block,
                # and the police and fire stations it displaces stand in the band, west of the plants, on the band street
                big = [r for r in relief if min(lots[r]["size"]) > q.band]
                if len(big) > 1 or any(max(lots[r]["size"]) > min(q.width, q.depth) for r in big):
                    sys.exit(f"relief {[lots[r]['name'] for r in big]} {[lots[r]['size'] for r in big]}: one lot of at most {q.width}x{q.depth} fits "
                             f"the civic block of {q.name}, a lot at most {q.band} deep fits its band; nothing else is free of zones")
                for what in big or ("police", "fire"):
                    plop(what, q, *q.block(*blocks[0]))
                z, x1 = q.band_z[0], q.ix + 57                     # plants: from the south-east corner westward, on the band street, a cell apart
                utilities = ["plant"] * a.plants + ([] if a.utility_centre else ["wte"] * a.wte)
                for n, what in enumerate(utilities + (["police", "fire"] if big else []) + [r for r in relief if r not in big]):
                    w, d = lots[what]["size"]
                    x1 -= n == len(utilities)                      # the plants slide a cell west (see plop); the pinned lots after them do not
                    if d > q.band:
                        w, d = d, w                                # a relief lot's short side across the band
                    if d > q.band or x1 - w + 1 < q.ix + q.sw:
                        sys.exit(f"{lots[what]['name']} {lots[what]['size']} does not fit the utility band of {q.name} "
                                 f"({a.plants} {lots['plant']['name']}, {a.wte} waste-to-energy, relief {[lots[r]['name'] for r in relief]})")
                    plop(what, q, x1 - w + 1, z, x1, z + d - 1, pin=n >= len(utilities))
                    x1 -= w + 1
            if q.utility:
                # layout revision 3 (--utility-centre W,R): blocks (2,3) and (2,4), next to the quarter's centre; lots pinned on their
                # exact footprints, each on one or two of the blocks' streets
                nw, nr = (int(v) for v in a.utility_centre.split(","))
                assert q.utility == {(2, 3), (2, 4)} and q.width == q.depth == 8 and nw <= 3 and nr <= 5, "--utility-centre: W <= 3, R <= 5, 8x8 blocks"
                (X, Z), (X1, Z1) = q.block(2, 3)[:2], q.block(2, 4)[:2]
                (ww, wd), (rw, rd) = lots["wte"]["size"], lots["recycling"]["size"]
                assert (ww, wd, rw, rd) == (4, 4, 3, 2), "the waste-to-energy lot is 4x4, the recycling centre 3x2"
                for x, z in [(X, Z), (X + 4, Z), (X, Z + 4)][:nw]:
                    plop("wte", q, x, z, x + 3, z + 3, pin=True)
                for x, z in [(X + 5, Z + 6), (X1, Z1), (X1 + 3, Z1), (X1, Z1 + 6), (X1 + 3, Z1 + 6)][:nr]:
                    plop("recycling", q, x, z, x + 2, z + 1, pin=True)
                if a.more_civic:
                    plop("elementary", q, X1, Z1 + 2, X1 + 2, Z1 + 5, pin=True)
                    plop("health", q, X1 + 5, Z1 + 2, X1 + 7, Z1 + 5, pin=True)
            for i0, k0, nc, nr, keys in q.windows:
                # relief windows (--relief-blocks): the first lot in the window's north-west corner (on its north and west
                # streets), the others from its south-east corner westward (on its south street, the first also on its east one)
                X0, Z0, X1, Z1 = q.block(i0, k0)[:2] + q.block(i0 + nc - 1, k0 + nr - 1)[2:]
                x1 = X1
                for n, what in enumerate(keys):
                    w, d = window_fit(lots[what]["size"], q)[2:]
                    rect = (X0, Z0, X0 + w - 1, Z0 + d - 1) if n == 0 else (x1 - w + 1, Z1 - d + 1, x1, Z1)
                    assert n == 0 or (rect[0] >= X0 and (rect[0] > X0 + window_fit(lots[keys[0]]["size"], q)[2] - 1 or
                                                          rect[1] > Z0 + window_fit(lots[keys[0]]["size"], q)[3] - 1)), \
                        f"{lots[what]['name']} does not fit beside {lots[keys[0]]['name']} in the window of {q.name}"
                    plop(what, q, *rect, pin=True)
                    x1 = rect[0] - 2 if n else x1
            # transit and pocket parks: the strip columns beside the arterials and the band row beside the north arterial
            wcol, ecol, rows = q.ix, q.ix + 59, [z for z in q.street_z if q.iz < z + 1 <= q.iz + 59]
            plop("subway", q, wcol, q.iz, wcol, q.iz)
            plop("subway", q, wcol, rows[len(rows) // 2] + 2, wcol, rows[len(rows) // 2] + 2)
            if not q.band_south:
                plop("subway", q, q.ix + 30, q.iz, q.ix + 30, q.iz)
            if q in pump_qs:
                for n in range(a.pumps // len(pump_qs)):           # a pipe row's pump in the east strip first, then one in the west strip
                    x, z = (q.ix + 57, q.ix + 1)[n // len(rows)], rows[n % len(rows)] + 1
                    if plop("pump", q, x, z, x, z):
                        pump_cells.append((x, z))
            for n, z in enumerate(rows):
                for col in (wcol, ecol):
                    plop("bus" if n % 2 == 0 else "pocket", q, col, z + 1, col, z + 1)
            if not q.band_south:
                for n, x in enumerate(range(q.ix + q.sw + 3, q.ix + 57, 7)):
                    plop("bus" if n % 2 == 0 else "pocket", q, x, q.iz, x, q.iz)
        for what, q, x, z in stops:                                # revision 2: a stop on a corner of every zoned block
            plop(what, q, x, z, x, z)

        # ---- subway under the transit columns / rows, pipes, power lines ----------------------------------------------------
        tubes = sorted({q.ix for q in quarters})
        for t in tubes:
            L.append(f"netline {SUBWAY} {t} {oz + 3} {t} {oz + 124}")
        for t in sorted(tube_z):
            L.append(f"netline {SUBWAY} {ox + 3} {t} {ox + 124} {t}")
        L += [f"netline {SUBWAY} {q.ix + 30} {q.iz} {q.ix + 30} {q.iz + 59}" for q in quarters if q.kind == "R"]   # under block column 4
        # pipes: one east-west pipe under every pump (a pump off a pipe cell feeds nothing but its own 7 rings), one trunk
        trunk, pipe_rows = pump_qs[0].ix + 56, sorted({z for _, z in pump_cells})
        assert len(pump_cells) == a.pumps and all(b - c >= 2 for c, b in zip(pipe_rows, pipe_rows[1:])), "pumps: all placed, pipe rows apart"
        assert max(b - c for c, b in zip([oz + 1] + pipe_rows, pipe_rows + [oz + 126])) <= 13, "pipe rows too far apart: a pass waters 6 cells either side"
        assert trunk not in tube_x and not set(pipe_rows) & tube_z, "a pipe would run along a subway tube"
        L.append(f"netline {PIPE} {trunk} {oz + 4} {trunk} {pipe_rows[-1]}")
        L += [f"netline {PIPE} {ox + 2} {z} {ox + 124} {z}" for z in pipe_rows]
        # the rows' east ends joined by a second trunk: a row cut once (a burnt lot takes its pipe piece) is still fed from both sides
        assert ox + 124 not in tube_x, "the east trunk would run along a subway tube"
        L.append(f"netline {PIPE} {ox + 124} {pipe_rows[0]} {ox + 124} {pipe_rows[-1]}")
        poles = sorted({q.ix + 58 for q in quarters})
        L += [f"powerline {x} {spare} {x} {oz + 4}" for x in poles] + [f"powerline {poles[0]} {spare} {poles[-1]} {spare}"]
        # A building, a zoned cell, a pole and a power line cell each wire the cells within 2 of them (Utilities exemplar
        # 0xa911e2f1; PowerSimulator.cpp UpdateWireBits), and a grid is the wired cells that touch. The stops on the band row
        # beside the north avenue wire rows up to iz+2 and the first block row wires down to iz+band-1, so in a band deeper
        # than 4 they are islands a stop apart: revision 7's three bus stops and one subway station east of x 72 in NE
        # (band 6) had no power. A power line along the band's second row, from the pole line's north end, joins them to the grid.
        for q in quarters:
            if not q.band_south and q.band > 4:
                assert q.ix + 58 in poles and q.iz + 1 == oz + 4, "the band's power line starts on the pole line's north end"
                L.append(f"powerline {q.ix + 58} {q.iz + 1} {q.ix + 1} {q.iz + 1}   # band row {q.name}")
        self.__dict__.update(zoned=zoned, stops=stops, planned=planned, pump_cells=pump_cells, pipe_rows=pipe_rows, poles=poles,
                             tubes=tubes, tube_z=sorted(tube_z))


def roadtest_tile(outdir, a, art_ew, art_ns, streets, skeleton, reports, last=(None, None)):
    """A tile's seam cases at their real cells, on an empty tile: every arterial full length (a road across a through avenue
    and across a road, the 3-cell avenue segments between the junctions at 125 and 129-130, a road 3 cells from a parallel
    avenue, 253-cell avenue drags), the given streets, then every power line and subway tube with the joins across the
    126-128 strips (skeleton: the build's own lines). b2check.py roads judges every netline and powerline."""
    name = {AVENUE: "avenue full length", ROAD: "closing road full length", STREET: "street"}
    ew, ns = art_ew + [s for e, _ in streets for s in e], art_ns + [s for _, n in streets for s in n]
    def edge(line):      # last: the tile's last cell (x, z); an avenue drag ending there makes a neighbour connection (--connect)
        w = [int(v) for v in line.split("#")[0].split()[1:]]
        east = w[2] == w[4]
        return f"avenue to the {'east' if east else 'south'} edge (neighbour connection)" if w[0] == AVENUE and w[3 if east else 4] == last[0 if east else 1] else None
    lines = [f"{l} {edge(l) or name[int(l.split()[1])]}" for l in drags(ew, ns)] + skeleton
    L = [o.format(*a.city) for o in OPEN] + ["establish"] + lines + reports + ["subways 40", "quit"]
    with open(os.path.join(outdir, "roadtest.txt"), "w") as f:
        f.write("\n".join(L) + "\n")
    return len(lines)


def city(outdir, ex, a, origins=None):
    """The shared wrapper: open, establish, every road of every district (drags()), each district's body, the joins across
    the seams, reports, save, quit; then grow.txt, layout.json and roadtest.txt. origins None: the single district at
    --origin (slice 1; its files are byte for byte revision 8's); else a tile, one district per (ox, oz)."""
    tile = origins is not None
    ds = [District(ox, oz, f"D{ox // 128}{oz // 128}") for ox, oz in origins] if tile else [District(a.origin, a.origin)]
    xs, zs, L = sorted({d.ox for d in ds}), sorted({d.oz for d in ds}), []
    for q in (q for d in ds for q in d.quarters if q.kind == "I" and a.utility_centre):
        q.utility = {(2, 3), (2, 4)}      # layout revision 3: before any relief window is opened (Quarter.window refuses an overlap)
    for q in (q for d in ds for q in d.quarters if q.kind == "R" and q.depth == 6 and a.more_civic):
        q.civic2 = {(q.nx // 2 - 1, q.nz // 2 + 1)}     # the block south of the hospital block
    funding = a.funding == "max"
    taxes = tax_lines(getattr(a, "taxes", ""))      # layout revision 3: the tax rates, set after the first funding max
    L += [o.format(*a.city) for o in OPEN] + ["establish"] + (["funding max"] if funding else []) + taxes + ["citystate open"]

    # ---- networks (order: drags()) -------------------------------------------------------------------------------------------
    # an avenue drag (and the closing roads) must span both lanes of every avenue it meets: one that starts or ends on
    # a single lane of a crossing avenue, or on the map's edge row, is refused ("Unsuitable area to build network",
    # b2/avprobe av.txt, av3.txt, av4.txt); so every arterial runs from the north/west lane cell lo to far. The drag runs
    # on the second of the two reserved cells (the tool lays the other lane on the first, z-1 / x-1). On a tile every
    # arterial of every district runs the tile's full length, first lane cell to last closing road (plan revision 2 item 2).
    # --connect S,E (a tile; layout revision 2): the avenues run on to the tile's south / east edge and end there, so the network
    # tool makes a neighbour connection (NetworkToolSolve.cpp AttemptNeighborConnections: only a drag's last cell on the
    # edge connects). The edge margin is lifted for these drags only. North and west cannot connect: the avenues at 1-2 run
    # along those edges, and a crossing avenue would leave a one-cell stub on the edge row (refused: b2/avprobe av3.txt).
    sides = set(a.connect.upper().split(",")) - {""}
    assert sides <= {"S", "E"}, "--connect takes S and E only"
    def arterials(own, across, edge):
        return [(t, o + c, across[0] + 1, edge if t == AVENUE and edge else across[-1] + 125)
                for o in own for t, c in ((AVENUE, 2), (AVENUE, 64), (ROAD, 125))]
    art_ew, art_ns = arterials(zs, xs, xs[-1] + 127 if "E" in sides else 0), arterials(xs, zs, zs[-1] + 127 if "S" in sides else 0)
    # --relief-blocks NAME[+NAME...]@DISTRICT[:I,K],...: reward lots in a window of industrial blocks (Quarter.window) at block
    # (I, K) (default 1,1) of the district's industrial quarter, opened before the streets are drawn
    windowed, modulo = {}, getattr(a, "relief_modulo", 0)      # modulo: --relief-modulo (tile only)
    for item in (i for i in a.relief_blocks.split(",") if i):
        names, _, where = item.partition("@")
        where, _, at = where.partition(":")
        d = district_named(ds, where or ("" if tile else "D00"), tile)
        if not d:
            sys.exit(f"--relief-blocks {item}: no district {where} among {[d.name or 'D00' for d in ds]}")
        keys = names.split("+")
        for key in keys:
            windowed[key] = pick(ex["rewards"], key)
        for d in repeated(ds, d, modulo):
            q = next(q for q in d.quarters if q.kind == "I")
            nc, nr = window_fit(windowed[keys[0]]["size"], q)[:2]
            q.window(*([int(v) for v in at.split(",")] if at else [1, 1]), nc, nr)
            q.windows[-1][4] += keys
    ew, ns = list(art_ew), list(art_ns)
    for d in ds:
        e, n = d.streets()
        ew, ns = ew + e, ns + n
    L += drags(ew, ns)

    # ---- the districts' bodies ---------------------------------------------------------------------------------------------
    svc = ex["services"]
    lots = {"elementary": pick(svc["elementary"], a.elementary), "high": pick(svc["high"], a.high), "health": pick(svc["health"], a.health),
            "police": pick(svc["police"], a.police), "fire": pick(svc["fire"], a.fire), "plant": pick(ex["power"], a.plant),
            "wte": pick(ex["power"], "WastetoEnergy"), "pump": pick(ex["water"], a.pump), "bus": ex["transit"]["bus"][0],
            "subway": ex["transit"]["subway"][0], "park": pick(ex["parks"], a.park), "pocket": pick(ex["parks"], a.pocket)}
    if a.market_in:
        lots["market"] = pick(ex["rewards"], a.market)
    if a.utility_centre:
        lots["recycling"] = pick(ex["garbage"], "Recycling")
    lots.update(windowed)
    relief = {d.name: [] for d in ds}                         # --relief NAME[@DISTRICT]: without a district, the n-th item takes the n-th
    for n, item in enumerate(i for i in a.relief.split(",") if i):
        fragment, _, where = item.partition("@")
        d = district_named(ds, where, tile) if where else ds[n % len(ds)]
        if not d or fragment in lots:
            sys.exit(f"--relief {item}: no district {where} among {[d.name or 'D00' for d in ds]}, or {fragment} is named twice")
        lots[fragment] = pick(ex["rewards"], fragment)
        for e in repeated(ds, d, modulo):      # a lot of one fragment per district it applies to (one-per-city rewards repeat: Russell 2026-12-18)
            relief[e.name].append(fragment)
    body_from = len(L)
    for d in ds:
        d.stamp(L, lots, a, relief[d.name])
    zoned, planned = [r for d in ds for r in d.zoned], [p for d in ds for p in d.planned]
    stops, pump_cells = [s for d in ds for s in d.stops], [c for d in ds for c in d.pump_cells]

    # ---- joins across the seams: one power grid, through subway tubes (pipes stay per district) -----------------------------
    at = {(d.ox, d.oz): d for d in ds}
    for d in ds:
        e, s = at.get((d.ox + 128, d.oz)), at.get((d.ox, d.oz + 128))
        if e:      # this district's pole row on to its neighbour's, south of the closing road; the tube rows joined end to end
            L.append(f"powerline {d.poles[-1]} {d.oz + 126} {e.poles[0]} {e.oz + 126}   # power line across the 126-128 strip {d.name} to {e.name}")
            L += [f"netline {SUBWAY} {d.ox + 124} {z} {e.ox + 3} {z}   # subway tube across the 126-128 strip {d.name} to {e.name}" for z in d.tube_z]
        if s:      # the south end of this district's west pole line on to the north end of its neighbour's; the tube columns joined
            L.append(f"powerline {d.poles[0]} {d.oz + 126} {s.poles[0]} {s.oz + 4}   # power line across the 126-128 strip {d.name} to {s.name}")
            L += [f"netline {SUBWAY} {x} {d.oz + 124} {x} {s.oz + 3}   # subway tube across the 126-128 strip {d.name} to {s.name}" for x in d.tubes]
    skeleton = [l if "#" in l else l + ("   # power line" if l.startswith("powerline") else "   # subway tube")
                for l in L[body_from:] if l.startswith(("powerline", f"netline {SUBWAY} "))]

    # ---- reports and the first save --------------------------------------------------------------------------------------
    x0, z0, x1, z1 = xs[0], zs[0], xs[-1] + 127, zs[-1] + 127
    seam_cells = [f"netcells {x - 5} {z - 5} {x + 4} {z + 4}" for x in xs[1:] for z in zs[1:]]      # where two seams cross: 123..132 on a 2x2 tile
    L += ["frames 60", f"lotsrect {x0} {z0} {x1} {z1}", "decline", "powerplants", "subways 40"]
    L += [f"pipecells {d.pump_cells[-1][0]} {d.pump_cells[-1][1]}" for d in ds] + [f"netcells {x0 + 1} {z0 + 1} {x0 + 6} {z0 + 6}"] + seam_cells
    for what in ("bus", "subway"):                             # the traffic connections around the first block-corner stop of each kind
        L += [f"cellconn {x - 1} {z - 1} {x + 1} {z + 1}" for kind, _, x, z in stops if kind == what][:1]
    # layout revision 3: the departments again (one the first building of its kind created after establish), their funding, garbage
    garbage = ["landfill"] if funding or a.utility_centre else []
    L += (["funding max", "funding report"] if funding else []) + (["taxes report"] if taxes else []) + garbage + [
          "zonecapacity", "citystate built", "savecity", "wait 3000", "citystate saved", "quit"]
    os.makedirs(outdir, exist_ok=True)
    with open(os.path.join(outdir, "build.txt"), "w") as f:
        f.write("\n".join(L) + "\n")

    # one growth chunk = one process: open, a.years game years at cheetah with no other action, reports, save
    days = a.years * 365
    q0 = ds[0].quarters[0]
    # a tile's extra report lines (information): the trips of one residential block beside a seam (in the first block row
    # south of a seam, else in the first residential column east of one) and every demand's cap ratio (bench-f2-caps binary)
    seam = next((d for d in ds if d.oz > zs[0]), None)
    seam_block = list(seam.quarters[0].block(CCOLS, 0)) if seam else next((list(d.quarters[0].block(CCOLS, 1)) for d in ds if d.ox > xs[0]), None)
    extra = (["triprect {} {} {} {}".format(*seam_block)] if seam_block else []) + (["demandcaps"] if a.demandcaps else [])
    G = [o.format(*a.city) for o in OPEN] + taxes + ["citystate begin", "simspeed 2", "frames 60", "simprofile reset", f"simdays {days} {days * 2000}",
         "simprofile", "citystate end", "decline", "fires", "pipebursts", "modesplit end", f"lotsrect {x0} {z0} {x1} {z1}", "zonecapacity", "powerplants",
         "budget"] + (["funding report"] if funding else []) + (["taxes report"] if taxes else []) + garbage + ["triprect {} {} {} {}".format(*q0.block(1, 1)), "freightprobe {} {} {} {}".format(*ds[0].quarters[-1].block(1, 1))] + extra + (
         ["triprect {} {} {} {}".format(*ds[0].quarters[-1].block(1, 1))] if sides else []) + [
         "savecity", "wait 3000", "citystate saved", "quit"]
    with open(os.path.join(outdir, "grow.txt"), "w") as f:
        f.write("\n".join(G) + "\n")

    radius = {what: lots[what].get("radius_cells") for what in ("elementary", "high", "health", "police", "fire")}
    count_of = lambda what: sum(p[0] == what for p in planned)
    quarters = [q for d in ds for q in d.quarters]
    # layout "lots" leave out a reward's exclusion id (b2exemplars.py; it stays in exemplars.json), so earlier recipes' layout.json is unchanged
    layout = {"origin": [x0, z0] if tile else a.origin, "city": a.city, "options": {k: v for k, v in vars(a).items() if k not in ("cmd", "outdir", "exemplars") and not (k in REV3 and v in ("", 0, "none"))
                                                                             and not (not tile and DISTRICT_OFF.get(k) == v)},
              "quarters": [{"name": q.name, "kind": q.kind, "block": [q.width, q.depth], "rect": [q.ix, q.iz, q.ix + 59, q.iz + 59]} for q in quarters],
              "zonerects": zoned, "zoned_cells": {k: sum((r[4] - r[2] + 1) * (r[5] - r[3] + 1) for r in zoned if r[0] == k) for k in "RCI"},
              "lots": {what: {k: v for k, v in lots[what].items() if k != "exclusion"} for what in lots}, "radius_cells": radius, "planned": planned,
              "histogram_summary": ex.get("histogram_summary"), "years_per_chunk": a.years,
              "capacity": {"power": len(ds) * a.plants * lots["plant"]["output"] + count_of("wte") * lots["wte"]["output"], "water": len(pump_cells) * lots["pump"]["output"]},
              "consumption": ex.get("consumption", {})}
    if funding or a.utility_centre or a.more_civic:      # layout revision 3: the disposal and service capacity as placed (at 100% funding)
        layout["capacity"]["garbage"] = {"wte": count_of("wte"), "wte_month": count_of("wte") * GARBAGE["wte"], "recycling": count_of("recycling"),
                                         "recycling_residents": count_of("recycling") * GARBAGE["recycling"]}
        layout["capacity"]["services"] = {what: {"buildings": count_of(what), "capacity": count_of(what) * lots[what].get("capacity", 0)}
                                          for what in ("health", "elementary", "high")}
    connections = []      # --connect: each edge avenue's two lane cells, the cell beyond the edge, and the region square across it
    for south, lines in ((True, art_ns), (False, art_ew)):
        for t, c, lo, hi in lines:
            if t != AVENUE or hi != (z1 if south else x1):
                continue
            for lane in (c - 1, c):
                cx, cz = (lane, z1 + 1) if south else (x1 + 1, lane)
                across = region_city_at(a.size, a.city[0] + (cx - x0) // 64, a.city[1] + (cz - z0) // 64)
                connections.append({"side": "S" if south else "E", "type": 8, "cell": [cx, cz], "city": list(across) if across else None})
    shown = {k or "D00": v for k, v in relief.items() if v}      # the single district is D00 here too
    in_windows = [{"quarter": q.name, "blocks": w[:4], "rect": list(q.block(w[0], w[1])[:2] + q.block(w[0] + w[2] - 1, w[1] + w[3] - 1)[2:]),
                   "lots": w[4], "planned": [p for p in planned if p[1] == q.name and p[0] in w[4]]} for q in quarters for w in q.windows]
    if tile:
        layout.update(size=a.size, districts=[{"name": d.name, "origin": [d.ox, d.oz], "rect": [d.ox, d.oz, d.ox + 127, d.oz + 127]} for d in ds],
                      relief=shown, triprect=seam_block, connections=connections, relief_blocks=in_windows)
    else:       # a district: only what its new options add, so with none of them revision 8's file is unchanged
        layout.update(({"size": a.size} if a.size != "medium" else {}) | ({"connections": connections} if sides else {}) |
                      ({"relief": shown} if shown else {}) | ({"relief_blocks": in_windows} if in_windows else {}))
    with open(os.path.join(outdir, "layout.json"), "w") as f:
        json.dump(layout, f, indent=1)
    cells = layout["zoned_cells"]
    roads = [l for l in L if l.startswith("netline") and int(l.split()[1]) in (ROAD, STREET, AVENUE)]
    count = lambda what: sum(p[0] == what for p in planned)
    if tile:       # the roadtest's streets: those of each district's quarter nearest the tile's centre (both sides of every seam)
        mid = ((x0 + x1 + 1) / 2.0, (z0 + z1 + 1) / 2.0)
        near = [min(d.quarters, key=lambda q: (q.ix + 30 - mid[0]) ** 2 + (q.iz + 30 - mid[1]) ** 2) for d in ds]
        windows = [d.streets(only=q) for d in ds for q in d.quarters if q.windows and q not in near]   # and the streets cut by a window
        tested = roadtest_tile(outdir, a, art_ew, art_ns, [d.streets(only=q) for d, q in zip(ds, near)] + windows, skeleton, seam_cells, (x1, z1))
    else:
        tested = roadtest(outdir, a)
    print(f"{'tile' if tile else 'district'}: {outdir}/build.txt ({len(L)} lines: {sum(l.startswith('netline') for l in L)} netline, of them {len(roads)} avenue, road and "
          f"street drags, {sum(l.startswith('powerline') for l in L)} powerline, {len(zoned)} zonerect, {len(planned)} placelot: {count('pump')} pumps "
          f"on {sum(len(d.pipe_rows) for d in ds)} pipe rows, {count('bus')} bus stops, {count('subway')} subway stations), grow.txt ({days} days)"
          f", roadtest.txt ({tested} drags); zoned cells R {cells['R']} C {cells['C']} I {cells['I']}"
          f"; rated power {layout['capacity']['power']} ({len(ds) * a.plants} {lots['plant']['name']}, {count('wte')} waste-to-energy), water {layout['capacity']['water']}"
          + (f"; garbage: {count('wte')} waste-to-energy {count('wte') * GARBAGE['wte']} a month, {count('recycling')} recycling centres "
             f"{count('recycling') * GARBAGE['recycling']} residents (at 100% sanitation funding); {count('health')} medical centres, {count('elementary')} elementary "
             f"and {count('high')} high schools" if "garbage" in layout["capacity"] else "")
          + ("; funding max after establish and before the save" if funding else "")
          + (f"; {lots['market']['name']} lot {lots['market']['lot']} in {a.market_in}: cap relief {lots['market']['cap_relief']}" if a.market_in else "")
          + "".join(f"; relief {lots[r]['name']} lot {lots[r]['lot']} {lots[r]['size']} in {where + '-' if where else ''}SE at "
                    f"{next(p[3:] for p in planned if p[0] == r and p[1] == (where + '-' if where else '') + 'SE')}: cap relief {lots[r]['cap_relief']}" for where, rs in relief.items() for r in rs)
          + "".join(f"; window {w['blocks'][2]}x{w['blocks'][3]} blocks at {w['blocks'][0]},{w['blocks'][1]} of {w['quarter']} {w['rect']}: "
                    + ", ".join(f"{lots[p[0]]['name']} {lots[p[0]]['size']} at {p[3:]} cap relief {lots[p[0]]['cap_relief']}" for p in w["planned"])
                    for w in layout.get("relief_blocks", [])))
    if connections:      # DemandSimulator.cpp EvaluateConnectionUtilization: distinct cities across the avenue (type 8) connections
        cities, per = {tuple(c["city"]) for c in connections if c["city"]}, {s: sum(c["side"] == s for c in connections) for s in "SE"}
        print(f"connections: {len(connections)} avenue connection cells (S {per['S']}, E {per['E']}), "
              f"{len(cities)} distinct neighbour cities {sorted(cities)}; Commercial Connections 0x3800 (CO$$ and CO$$$ caps) "
              f"+= 20000 x log2({max(1, len(cities))}) = {20000 * math.log2(max(1, len(cities))):.0f}; freight arriving there feeds Industrial Connections 0x4800 "
              f"(I-D, I-M, I-HT caps) at 20 per trip" + ("" if all(c["city"] for c in connections) else "; SOME CELLS FACE NO REGION SQUARE (--size large-n, medium-n)"))


def caps(out, size, days):
    """A read-only script for a copy of a grown city: every demand's cap ratio as loaded and after DAYS simulated days; no save."""
    L = [o.format(*REGIONS[size][3]) for o in OPEN] + ["citystate begin", "frames 60", "demandcaps", "simspeed 2", f"simdays {days} {days * 2000}",
         "demandcaps", "decline", "citystate end", "quit"]
    with open(out, "w") as f:
        f.write("\n".join(L) + "\n")
    print(f"caps: {out} ({size} tile at {REGIONS[size][3]}, {days} days between the two demandcaps reports)")


def check(ex, mods_conf, scripts, size, growth):
    """Fails on: placelot of a growable (zone types 1-9) lot, lua of any kind, growtract, a cheat command, or a
    mod outside the agreed list."""
    allowed = allowed_mods(size, growth)
    bad = [f"mods.conf: {l.strip()}" for l in open(mods_conf) if l.strip() and l.split("=")[0].strip() not in allowed]
    for path in scripts:
        for n, line in enumerate(open(path), 1):
            words = line.split("#")[0].split()
            if words and (words[0] in ("lua", "slua", "alua", "growtract", "command", "type", "cheats") or
                          (words[0] == "placelot" and words[1].lower() not in ex["plop"])):
                bad.append(f"{path}:{n}: {line.strip()}")
    print("\n".join(bad) if bad else f"check: ok ({len(scripts)} scripts, mods {sorted(allowed)})")
    return 1 if bad else 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("sandbox"); s.add_argument("dir"); s.add_argument("--size", choices=list(REGIONS), default="medium"); s.add_argument("--fast", action="store_true")
    d = sub.add_parser("district"); d.add_argument("outdir"); d.add_argument("exemplars")
    d.add_argument("--origin", type=int, default=0); d.add_argument("--city", default=None, help="region cell of the tile to open (default: the --size region's)")
    d.add_argument("--size", choices=["medium", "medium-n"], default="medium", help="medium-n: a region with four empty neighbour tiles (for --connect)")
    d.add_argument("--relief", default="", help="the same as in `tile`; the district is D00, so NAME or NAME@D00 (no other @DISTRICT)")
    d.add_argument("--connect", default="", help="the same as in `tile`: S,E; the neighbour cities are there only with --size medium-n")
    d.add_argument("--relief-blocks", default="", help="the same as in `tile`; NAME[+NAME...] or NAME[+NAME...]@D00[:I,K]")
    d.add_argument("--demandcaps", type=int, default=0, help="1: a demandcaps line in grow.txt (a tile's default; the bench-f2-caps binary)")
    t = sub.add_parser("tile"); t.add_argument("outdir"); t.add_argument("exemplars")
    t.add_argument("--districts", default="2x2", help="columns x rows of 128x128 districts"); t.add_argument("--size", choices=list(REGIONS), default="large")
    t.add_argument("--city", default=None, help="region cell of the tile to open (default: the --size region's)")
    t.add_argument("--relief", default="Zoo_", help="reward buildings NAME[@DISTRICT],... (exemplar name fragments; cap relief 0x27812840), "
                   "each in its district's industrial quarter; e.g. Zoo_@D00,MnrLgStadium@D11,ConventionCtr@D10,StockExchange@D10,AdvResearchCenter@D01")
    t.add_argument("--relief-modulo", type=int, default=0, help="N: every --relief and --relief-blocks item @Dxy also applies to the districts "
                   "whose x and y are congruent to its modulo N (2 on a 4x4 tile: the 256 relief set once per 2x2 block); 0: off")
    t.add_argument("--connect", default="", help="S,E: the avenues end on the tile's south / east edge (neighbour connections; "
                   "a region with neighbour tiles: --size large-n)")
    t.add_argument("--relief-blocks", default="", help="reward lots in a window of industrial blocks NAME[+NAME...]@DISTRICT[:I,K],...; "
                   "e.g. AreaControlTower+RadioStation@D01")
    t.add_argument("--utility-centre", default="", help="W,R: W waste-to-energy plants (<= 3, instead of --wte in the band) and R recycling "
                   "centres (<= 5) in industrial blocks (2,3) and (2,4) beside the quarter's centre (layout revision 3), e.g. 3,4")
    t.add_argument("--taxes", default="", help="R=8.0[,C=...,I=...] (or all=RATE): `taxes` lines right after the first funding max in build.txt "
                   "and after the open in grow.txt, `taxes report` in the end reports (percent; layout revision 3; REPORT_B2 512 demand investigation)")
    t.add_argument("--demandcaps", type=int, default=1, help="0: no demandcaps line in grow.txt (a binary without the verb stops on it)")
    for d in (d, t):
        d.add_argument("--years", type=int, default=5)
        d.add_argument("--plants", type=int, default=5); d.add_argument("--wte", type=int, default=1)
        d.add_argument("--pumps", type=int, default=32, help="split evenly over the --pumps-in quarters: one per street row, then a second one")
        d.add_argument("--pumps-in", default="NW,SW", help="quarters with the same west edge (one trunk); not the industrial one")
        for name, default in (("plant", "NuclearPowerPlant"), ("pump", "WaterPumpingStation_1F49"), ("elementary", "larger_elementary"),
                              ("high", "large-high-school"), ("health", "LargeMedicalCenter"), ("police", "DeluxePrecinct"),
                              ("fire", "4engineStationHouse"), ("park", "Plaza3"), ("pocket", "ParkPlayground1"), ("market", "FarmersMarket")):
            d.add_argument("--" + name, default=default, help="exemplar name fragment")
        d.add_argument("--funding", choices=["none", "max"], default="none", help="max: funding max after establish and before the save, "
                       "funding report and landfill in the end reports (layout revision 3; the bench-f2-caps2 binary)")
        d.add_argument("--more-civic", type=int, default=0, help="1: more medical centres and elementary schools in the civic blocks' free rows "
                       "(layout revision 3)")
        d.add_argument("--market-in", default=None, help="the residential quarter whose hospital block takes the market (a tile: of every "
                       "district; default none, the relief is city-wide; a district: NW, unless --relief or --relief-blocks is given)")
    k = sub.add_parser("caps"); k.add_argument("out"); k.add_argument("--size", choices=list(REGIONS), default="medium"); k.add_argument("--days", type=int, default=31)
    c = sub.add_parser("check"); c.add_argument("exemplars"); c.add_argument("mods"); c.add_argument("scripts", nargs="+")
    c.add_argument("--size", choices=list(REGIONS), default="medium"); c.add_argument("--growth", action="store_true")
    a = ap.parse_args()
    if a.cmd == "sandbox":
        sandbox(a.dir, a.size, a.fast)
    elif a.cmd == "district":
        a.city, a.utility_centre = [int(v) for v in a.city.split(",")] if a.city else list(REGIONS[a.size][3]), ""
        if a.market_in is None:
            a.market_in = "" if a.relief or a.relief_blocks else "NW"
        city(a.outdir, json.load(open(a.exemplars)), a)
    elif a.cmd == "tile":
        a.city = [int(v) for v in a.city.split(",")] if a.city else list(REGIONS[a.size][3])
        a.market_in = a.market_in or ""
        nx, nz = (int(v) for v in a.districts.split("x"))
        city(a.outdir, json.load(open(a.exemplars)), a, [(128 * i, 128 * k) for k in range(nz) for i in range(nx)])
    elif a.cmd == "caps":
        caps(a.out, a.size, a.days)
    else:
        return check(json.load(open(a.exemplars)), a.mods, a.scripts, a.size, a.growth)
    return 0


if __name__ == "__main__":
    sys.exit(main())
