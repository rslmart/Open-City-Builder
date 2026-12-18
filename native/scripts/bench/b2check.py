#!/usr/bin/env python3
"""OCB-B2 checker: reads the build log and the growth chunk logs and evaluates "functions" (plan revision 2).

  b2check.py LAYOUT.json BUILD.log [CHUNK.log... HOLD.log] [--mods MODS.conf] [--provenance FILE] [--save CITY.sc4]
             [--fill 0.8] [--floor 0.2] [--routed 0.9] [--district-limit 0.08] [--growth]
  b2check.py roads ROADTEST.log        every drag and power line of b2gen's roadtest.txt with its label; exit 1 on any failure

With the build log alone: the build checks only (diagnostics). With chunk logs: the qualification of the city; the logs
are given in order and the last one is the hold test (five game years with no script action and no speed mod). Then every
criterion is judged, and evidence that is missing fails its criterion. A failed criterion exits 1.

Lots: a grown lot is one whose first cell lies in a zonerect of the layout (R, C, I); a placed lot is one the build
plopped (zone type 15; the build log's placelot rectangles). Criteria 1b, 3, 4 and 5 count grown lots only (DECISIONS
2026-12-17); the placed lots have their own power / water line.
  build    every netline and powerline without failure, every zonerect placed (rows the zone tool cut its own streets
           through are counted and listed as expected, not failed), every placelot placed
  0 proof  the hold is the log named hold*, it simulated at least years_per_chunk x 365 days without "simdays gave up", and its
           run had no fastcheetah (the run's line in provenance.txt, beside the log unless --provenance; else --mods)
  1 hold   end population >= 95% of the population at the chunk's start, and > 0
  1b fill  developed (occupied or livable) area of the grown lots >= --fill of the cells the zone tool really zoned (the
           build log; 0.80; DECISIONS 2026-12-17); also given against the planned zoned cells
  2 paths  simprofile "traffic state 17" + "traffic state 18" ms per day >= --floor (needs SC4_SIMPROFILE=1)
  2b trips routed commuters >= --routed of the commuters (modesplit)
  3 decay  abandoned grown lots <= 5% of the developed (occupied, livable or abandoned) grown lots, from lotsrect;
           reported with it: the vacate reasons, the abandoned lots by zone kind and water, the residential ones by
           wealth against the occupied ones, the burnt lots (state 6: a fire's demolition also takes the pipe and
           subway pieces under the lot), and each developer type's growth / decline tract lists and demand
  4 power  no developed grown lot needing power without it, none without water (lotsrect), plants produce >= demand;
           no placed lot that needs power without it, none that consumes water (layout "consumption") without it
           per chunk: plants' output / demand, the worst plant wear, and the demand summed from the built lots' buildings
           (layout "consumption": power, water) against the layout's rated capacity; the game has no water report
  5 cover  education, high school, health, police, fire: >= 80% of the developed residential lots lie within the
           exemplar radius of a placed building (lot centre to building centre; positions from the build log's placelot lines)
  6 mods   mods.conf holds only the agreed mods (b2gen.allowed_mods); the save's sha256 is printed beside it
A tile (layout "districts", b2gen.py tile): every criterion above is judged over the whole tile with the same definitions, and
  3b decay per district  abandoned grown lots <= --district-limit (8%) of the developed grown lots of every district (a lot
           belongs to the district its first cell lies in); printed with each district's fill of its planned zoned cells
  3c connections  size huge-n (the 512 tile) only: every avenue connection of the layout made (per side two lane connections per drag),
           none missing, 8 distinct neighbour cities (the south and east sides' four medium tiles each)
Information on a tile, not judged: the trips of the seam-side block (layout "triprect", the hold log's triprect section):
lots, trips, commuters and the share whose "dest" cell lies in another district; the demandcaps lines (bench-f2-caps binary);
the neighbour connections the build's drags made per side against the layout's (layout "connections", b2gen --connect; judged at
512, 3c), and the freight trips with their destination cells (modesplit, freightprobe). `roads` prints the connections per side too.
Information (layout revision 3, not judged): each chunk's garbage from the landfill report (bench-f2-caps2 binary): last month's
production, recycled share, garbage converted to energy against the waste-to-energy capacity (and capacity / production), what
was landfilled or abducted, the garbage left on cells; the departments' funding against their maximum (funding report), from
the last log that has one, and the build's `funding max` summary (the judged part is above).
  0 fires  no supplied log (the hold included) reports fire damage (fires line: burning, phase, damaged, toast or ongoing not 0),
           and every log has its fires line; a "cause N" value alone with those at 0 is allowed
  funding  when the layout asked for --funding max (options "funding": "max"): the build and every checkpoint log report a complete
           funding summary with 0 departments below their maximum (a missing summary fails); without it no judgement
Reported, not judged: days per second, with a flag on every run that had a fire (fires: phase != 0 or damaged > 0): a
disaster pauses the simulator, so that run's days per second include paused time and are not comparable; whether the
run had SC4_NORANDOMFIRE=1 (provenance); the idle-time filler (the "agent cSC4PropDeveloper" profile line: idle
passes, ms per day); mode split; fill per quarter (the 6x6 against the 6x8 half). Jobs are not in any report.
"""
import argparse
import hashlib
import json
import os
import re
import sys

from b2gen import allowed_mods

LOT = re.compile(r"lotsrect: lot (\d+),(\d+)\.\.(\d+),(\d+) state (\d+) building (\w+) wealth (\d+) .*?needspower (\d) power (\d) facing \d+(?: water (\d))?")
PLACED = re.compile(r"placelot (\w+) at (-?\d+),(-?\d+) facing -?\d+: can (\d) .*? placed (\d) rect (-?\d+),(-?\d+)\.\.(-?\d+),(-?\d+)")
ZONED = re.compile(r"zonerect: type (\d+) \((\d+),(\d+)\)-\((\d+),(\d+)\) (\w+) .*?, (\d+) cells now")
STATE = re.compile(r"citystate (\S*): date (\S+) day (\d+) funds (-?\d+) population (-?\d+)")
PROFILE = re.compile(r"simprofile: (.+?)\s+calls\s+\d+ total\s+[0-9.]+ ms\s+per day\s+([0-9.]+) ms")
DECLINE = re.compile(r"decline: lots unbuilt (\d+), (?:construction|waiting) (\d+), (?:occupied|constructing) (\d+), livable (\d+), abandoned (\d+)")
PLANT = re.compile(r"powerplants: plant \S+ state \d+ rated (\d+) wear ([0-9.]+) condition ([0-9.]+)")
POWER = re.compile(r"powerplants: last pass produced (-?\d+) consumed (-?\d+) demand (-?\d+)")
DAYS = re.compile(r"simdays: (\d+) days in \d+ frames, \d+ ms \(([0-9.]+) days per second\)")
SPLIT = re.compile(r"modesplit \S*: commuters (\d+) routed (\d+) unrouted (\d+).*?bus (\d+).*?subway (\d+)")
FIRES = re.compile(r"fires: (\d+) burning, phase (\d+),.*? damaged (\d+)(?:, toast (\d+), ongoing (\d+))?")
RUN = re.compile(r"^\S+ (\S+): game (\w+) script (\w+) mods \[([^\]]*)\] env \[([^\]]*)\]", re.M)      # b2run.sh play
REASONS = re.compile(r"abandoned \d+ \(reasons([^)]*)\)")
DEVELOPERS = re.compile(r"decline: developers \(type:growth/decline lists, demand\)(.*)")
# LotDeveloper.cpp UpdateLot (the last failing test names the reason), TractDeveloper.cpp (5, 6)
REASON = {0: "none recorded", 1: "desirability", 2: "no power", 3: "no water", 4: "no road / job / commute", 5: "tract developer (5)", 6: "tract developer (6)"}
# cSC4BuildingDevelopmentSimulator::GetDeveloperType_Static (purpose, wealth)
TRIP = re.compile(r"triprect:   type \d+ strategy \d+ flags \w+ status \d+ count (\d+) dest (-?\d+),(-?\d+) length ([0-9.]+)")
# NativeNetworkTool.cpp NativeLayNetworkLine: a drag whose last cell is on the city edge reports the connection it made
CONNECT = re.compile(r"netline (\d+) \S+ -> \S+: neighbor connection possible \(type (\d+) at (-?\d+),(-?\d+) side \d+\), failure (\d), city connections (\d+) -> (\d+)")
FREIGHT = re.compile(r"freightprobe: (\d+) freight destination cells")
CAP = re.compile(r"demandcaps: demand (\w+) id (\w+) supply (-?[0-9.]+) demand (-?[0-9.]+) active (-?[0-9.]+) cap ([0-9.]+)")
# layout revision 3 (bench-f2-caps2): NativeLandfill.cpp NativeLandfillReport, NativeCity.cpp FundingReport
UNCOLLECTED = re.compile(r"landfill: \d+ zones, .*? uncollected (\d+) landfilled (-?\d+)")
GARBAGE = re.compile(r"landfill: garbage last month produced (-?\d+) recycled (-?[0-9.]+) converted (-?\d+) incinerated (-?\d+) landfilled (-?\d+) "
                     r"exported (-?\d+) imported (-?\d+) abducted (-?\d+); waste-to-energy capacity (\d+) incinerator capacity (\d+) "
                     r"recycling effect ([0-9.]+) sanitation efficiency ([0-9.]+)")
FUNDING = re.compile(r'funding (max|report): department (\w+) "([^"]*)" group \w+ funding ([0-9.]+)% -> ([0-9.]+)% max ([0-9.]+)% buildings (\d+) '
                     r"local ([0-9.]+)-([0-9.]+)% -> ([0-9.]+)-([0-9.]+)% raised (\d+)( fixed)?")
FUNDED = re.compile(r"funding (max|report): (\d+) departments, (\d+) changed, (\d+) below their maximum")
# bench verb taxes (NativeCity.cpp TaxesCommand): "taxes report: type 0 R$ 9.0%", or "taxes R: type 0 R$ 9.0% -> 8.0%" when it sets
TAXES = re.compile(r"taxes (report|R|C|I|all): type (\d+) (\S+) ([0-9.]+)%(?: -> ([0-9.]+)%)?")
DEVELOPER = {"1010": "R$", "1020": "R$$", "1030": "R$$$", "3110": "CS$", "3120": "CS$$", "3130": "CS$$$", "3320": "CO$$", "3330": "CO$$$",
             "4100": "I-agriculture", "4200": "I-dirty", "4300": "I-manufacturing", "4400": "I-high-tech"}


def connections(text):
    """Neighbour connections the build's drags made, per side of the city (the connection cell lies just outside it, so on the
    south side z is the city's size and above x, on the east side x is): side -> [drags, connection records added];
    "missing": the drags whose connection the neighbours simulator does not hold afterwards."""
    sides = {}
    for m in CONNECT.finditer(text):
        x, z = int(m.group(3)), int(m.group(4))
        side = "N" if z < 0 else "W" if x < 0 else "S" if z > x else "E"
        row = sides.setdefault(side, [0, 0])
        row[0] += 1
        row[1] += int(m.group(7)) - int(m.group(6))
    sides["missing"] = len(re.findall(r"netline: connection at \S+ MISSING", text))
    return sides


def connections_gap(made, conns, cities=8):
    """The 512 tile's criterion (slice 3): every edge avenue connection the layout lists was made (per side: two lane connections per
    drag, each of them recorded), none reported missing, and the connection cells face `cities` distinct neighbour cities.
    Returns (ok, detail)."""
    want = {}
    for c in conns:
        want[c["side"]] = want.get(c["side"], 0) + 1
    seen = {tuple(c["city"]) for c in conns if c["city"]}
    short = [f"{s} {made.get(s, [0, 0])[0]} drags, {made.get(s, [0, 0])[1]} of {n}" for s, n in sorted(want.items())
             if made.get(s, [0, 0]) != [n // 2, n]]
    ok = bool(conns) and not short and not made.get("missing") and len(seen) == cities and all(c["city"] for c in conns)
    return ok, (f"{sum(min(made.get(s, [0, 0])[1], n) for s, n in want.items())} of {len(conns)} connections, {made.get('missing', 0)} reported missing, "
                f"{len(seen)} distinct neighbour cities (need {cities})" + ("; short: " + ", ".join(short) if short else ""))


def chunk(path):
    text = open(path, errors="replace").read()
    states = {m.group(1): (m.group(2), int(m.group(5))) for m in STATE.finditer(text)}
    lots = [[int(v) if v is not None else None for v in m.group(1, 2, 3, 4, 5, 8, 9, 10)] + [m.group(6), int(m.group(7))] for m in LOT.finditer(text)]
    profile = {m.group(1).strip(): float(m.group(2)) for m in PROFILE.finditer(text)}
    return {"path": path, "name": os.path.splitext(os.path.basename(path))[0], "fires": FIRES.search(text), "states": states, "lots": lots, "profile": profile, "decline": DECLINE.search(text),
            "power": POWER.search(text), "plants": [(int(r), float(w), float(c)) for r, w, c in PLANT.findall(text)], "days": DAYS.search(text), "split": SPLIT.search(text),
            "reasons": REASONS.search(text), "developers": DEVELOPERS.search(text),
            "gave_up": "simdays gave up" in text, "garbage": (GARBAGE.findall(text) or [None])[-1], "uncollected": (UNCOLLECTED.findall(text) or [None])[-1],
            "funding": FUNDING.findall(text), "funded": FUNDED.findall(text), "taxes": TAXES.findall(text)}


def garbage_line(c):
    """Layout revision 3: last month's garbage against the disposal capacity (landfill report), or None without the report."""
    g, u = c["garbage"], c["uncollected"]
    if not g:
        return None
    produced, recycled, converted, incinerated, landfilled, exported, _, abducted, wte, _, effect, efficiency = g
    p = int(produced)
    return (f"garbage: produced {p}, recycled {recycled} (effect {float(effect):.3f}), converted {converted}, burnt (the port counts waste-to-energy as incinerated) {incinerated} of waste-to-energy capacity {wte} "
            f"(capacity / production {int(wte) / p if p > 0 else 0:.2f}; with the recycled share {(int(wte) + float(recycled)) / p if p > 0 else 0:.2f}), "
            f"landfilled {landfilled}, exported {exported}, abducted {abducted}; left on cells {u[0] if u else '?'}; sanitation efficiency {float(efficiency):.2f}")


def fire_damage(c):
    """Judged: why this log's fires line shows fire damage (burning, phase, damaged, toast, ongoing), [] when it shows none, or
    ["no fires line"] when the evidence is missing. A cause value alone (the line's "cause N") is not damage."""
    f = c["fires"]
    if not f:
        return ["no fires line"]
    names = ("burning", "phase", "damaged", "toast", "ongoing")
    vals = (f.group(1), f.group(2), f.group(3), f.group(4), f.group(5))
    return [f"{n} {v}" for n, v in zip(names, vals) if v is not None and int(v) != 0]


def funding_gap(rows, summaries):
    """Judged with --funding max: the last complete summary (departments, below their maximum) and the department rows it
    covers, as (ok, detail); a missing summary, an incomplete row set, or any department below its maximum fails."""
    if not summaries:
        return False, "no funding summary"
    kind, n, _, below = summaries[-1]
    mine = [r for r in rows if r[0] == kind][-int(n):] if int(n) else []
    low = [r for r in mine if funding_below(r)]
    ok = int(n) > 0 and len(mine) == int(n) and int(below) == 0 and not low
    return ok, (f"funding {kind}: {n} departments, {len(mine)} rows, {below} below their maximum"
                + "".join(f"; {r[1]} {r[2] or '?'} at {r[4]}% (max {r[5]}%)" for r in low))


def funding_below(r):
    return float(r[4]) < float(r[5]) - 0.5 or (int(r[6]) and float(r[9]) < float(r[5]) - 0.5)


def funding_lines(rows, summary, where):
    """Layout revision 3: the departments' funding (funding report / funding max) against their maximum."""
    below = [r for r in rows if funding_below(r)]
    head = f"INFO  funding ({where}, {rows[0][0] if rows else '?'}): " + (f"{summary[-1][1]} departments, {summary[-1][3]} below their maximum" if summary else f"{len(rows)} departments")
    return [head] + [f"      {r[1]} {r[2] or '?'}: {r[3]}% -> {r[4]}% (max {r[5]}%), {r[6]} buildings at {r[9]}-{r[10]}%{' (fixed)' if r[12] else ''}"
                     + ("  BELOW MAXIMUM" if r in below else "") for r in rows]


def roads(path) -> int:
    """The scenario echo ("scenario N: netline ... # label", or powerline) precedes each result line; an echo without its
    comment (the game drops it) leaves the line named by its network, direction and, from 200 cells, "full length"."""
    label, tally, kinds = "", {}, {"0": "road", "3": "street", "4": "pipe", "6": "avenue", "7": "subway tube"}
    def named(kind, ends):
        (x0, z0), (x1, z1) = ([int(v) for v in e.split(",")] for e in ends.split(" -> "))
        return label if label != "unlabelled" else (f"{kind} {'east-west' if z0 == z1 else 'north-south'}"
                                                    + (" full length" if abs(x1 - x0) + abs(z1 - z0) >= 200 else ""))
    for line in open(path, errors="replace"):
        echo = re.match(r"scenario \d+: (?:netline|powerline) [^#]*(?:#\s*(.*))?$", line.strip())
        if echo:
            label = (echo.group(1) or "unlabelled").split(",")[0]
        done = re.match(r"netline (\d+) (\S+ -> \S+): .*failure (\d)", line)
        if done:
            ok = done.group(3) == "0"
            name = named(kinds.get(done.group(1), "network " + done.group(1)), done.group(2))
            tally.setdefault(name, []).append(ok)
            print(f"{'ok  ' if ok else 'FAIL'}  netline {done.group(1)} {done.group(2)}  {name}")
        wire = re.match(r"powerline (\S+ -> \S+): (\d+) poles.*failure 0x(\w+)", line)
        if wire:
            ok = int(wire.group(2)) > 0 and int(wire.group(3), 16) == 0
            tally.setdefault(named("power line", wire.group(1)), []).append(ok)
            print(f"{'ok  ' if ok else 'FAIL'}  powerline {wire.group(1)}  {named('power line', wire.group(1))}")
    for name, rows in tally.items():
        print(f"{name}: {sum(rows)} of {len(rows)} drags laid")
    bad = sum(not ok for rows in tally.values() for ok in rows)
    made = connections(open(path, errors="replace").read())
    print("neighbour connections: " + (", ".join(f"{k} {v[0]} drags, {v[1]} connections" for k, v in sorted(made.items()) if k != "missing") or "none")
          + f"; {made['missing']} reported missing")
    print(f"{'PASS' if tally and not bad else 'FAIL'}  roadtest: {sum(len(r) for r in tally.values())} drags, {bad} failed")
    return 0 if tally and not bad else 1


def main() -> int:
    if sys.argv[1:2] == ["roads"]:
        return roads(sys.argv[2])
    ap = argparse.ArgumentParser()
    ap.add_argument("layout"); ap.add_argument("build"); ap.add_argument("chunks", nargs="*")
    ap.add_argument("--mods"); ap.add_argument("--save"); ap.add_argument("--growth", action="store_true", help="mods.conf may hold fastcheetah")
    ap.add_argument("--provenance", help="b2run.sh's provenance.txt (default: beside the hold log)")
    ap.add_argument("--fill", type=float, default=0.8); ap.add_argument("--floor", type=float, default=0.2)
    ap.add_argument("--routed", type=float, default=0.9)
    ap.add_argument("--district-limit", type=float, default=0.08, help="a tile: abandoned share of each district's developed grown lots")
    a = ap.parse_args()
    layout = json.load(open(a.layout))
    results = []
    def judge(name, ok, detail):
        results.append(ok)
        print(f"{'PASS' if ok else 'FAIL'}  {name}: {detail}")

    # ---- build log -------------------------------------------------------------------------------------------------------
    build = open(a.build, errors="replace").read()
    failed_lines = re.findall(r"netline \d+ [^\n]*failure 1[^\n]*", build)
    reasons = re.findall(r'netline: failure reason "([^"]*)"', build)
    failed_lines += re.findall(r"powerline [^\n]*(?:: 0 poles|failure 0x(?!0\b))[^\n]*", build)   # any nonzero failure code
    zones = [(m.group(6), (int(m.group(4)) - int(m.group(2)) + 1) * (int(m.group(5)) - int(m.group(3)) + 1), int(m.group(7)), m.group(0),
              {"3": "R", "6": "C", "9": "I"}.get(m.group(1))) for m in ZONED.finditer(build)]
    really = {k: sum(z[2] for z in zones if z[0] == "placed" and z[4] == k) for k in "RCI"}      # cells the zone tool zoned
    refused = [z[3] for z in zones if z[0] != "placed"]
    short = [z[3] for z in zones if z[0] == "placed" and z[2] != z[1]]      # the zone tool's own streets inside a deep row
    placed = [(m.group(1).lower(), int(m.group(5)), [int(v) for v in m.group(6, 7, 8, 9)]) for m in PLACED.finditer(build)]
    missing = [p[0] for p in placed if not p[1]]
    drags = len(re.findall(r"^(?:netline \d+|powerline) ", build, re.M))
    judge("build networks", drags > 0 and not failed_lines, f"{drags} drags and power lines, {len(failed_lines)} failed {sorted(set(reasons))}"
          + "".join("\n      " + l for l in failed_lines))
    judge("build zones", len(zones) == len(layout["zonerects"]) and not refused,
          f"{len(zones)} of {len(layout['zonerects'])} zonerects reported, {len(refused)} refused; {len(short)} placed with "
          f"{sum(z[1] - z[2] for z in zones if z[0] == 'placed')} cells taken by the zone tool's own streets (expected)"
          + "".join("\n      " + l for l in refused[:8]))
    judge("build lots", len(placed) == len(layout["planned"]) and not missing,
          f"{len(placed)} of {len(layout['planned'])} placelot reported, {len(missing)} not placed {sorted(set(missing))}")
    if "connections" in layout:      # information (layout revision 2, --connect): the neighbour connections made, per side, against the layout's
        made, want = connections(build), {}
        for c in layout["connections"]:
            want[c["side"]] = want.get(c["side"], 0) + 1
        cities = sorted({tuple(c["city"]) for c in layout["connections"] if c["city"]})
        print("INFO  neighbour connections: " + (", ".join(f"{s} {made.get(s, [0, 0])[0]} drags, {made.get(s, [0, 0])[1]} of {want.get(s, 0)} connections"
              for s in sorted(set(want) | set(made) - {"missing"})) or "none expected") + f"; {made['missing']} reported missing; "
              f"{len(cities)} distinct neighbour cities expected {cities}")
        if layout.get("size") == "huge-n":      # slice 3 (plan revision 2 item 6): a criterion at 512; information at 256 and 128
            judge("neighbour connections", *connections_gap(made, layout["connections"]))
    built_funding = [r for r in FUNDING.findall(build) if r[0] == "max"]
    if layout.get("options", {}).get("funding") == "max":      # judged: every department at its maximum after the build (layout option --funding max)
        ok, detail = funding_gap(FUNDING.findall(build), FUNDED.findall(build))
        judge("build funding", ok, detail)
    if built_funding:
        last_max = built_funding[-len({r[1] for r in built_funding}):]
        print(f"INFO  build funding max: {len(last_max)} departments set at their maximum the last time, "
              f"{sum(float(r[4]) < float(r[5]) - 0.5 for r in last_max)} below it; summaries {[f[1:] for f in FUNDED.findall(build) if f[0] == 'max']}")
    build_garbage = garbage_line({"garbage": (GARBAGE.findall(build) or [None])[-1], "uncollected": (UNCOLLECTED.findall(build) or [None])[-1]})
    if build_garbage:
        print("INFO  build " + build_garbage)
    by_lot = {v["lot"].lower(): k for k, v in layout["lots"].items()}
    centres = {}
    for lot, ok, r in placed:
        if ok and by_lot.get(lot) in layout["radius_cells"]:
            centres.setdefault(by_lot[lot], []).append(((r[0] + r[2] + 1) / 2.0, (r[1] + r[3] + 1) / 2.0))
    kind_at, quarter_at = {}, {}
    for kind, quarter, x0, z0, x1, z1 in layout["zonerects"]:
        for x in range(x0, x1 + 1):
            for z in range(z0, z1 + 1):
                kind_at[(x, z)], quarter_at[(x, z)] = kind, quarter

    plopped = {(r[0], r[1]) for _, ok, r in placed if ok}        # first cells of the lots the build placed (the tool may shift a lot a cell)

    # ---- chunks ----------------------------------------------------------------------------------------------------------
    chunks = [chunk(p) for p in a.chunks]
    if not chunks:
        print("no chunk logs: build checks only")
        return 0 if all(results) else 1
    last = chunks[-1]
    prov_path = a.provenance or os.path.join(os.path.dirname(os.path.abspath(last["path"])), "provenance.txt")
    runs = {m.group(1): (m.group(4).split(), m.group(5).split()) for m in RUN.finditer(open(prov_path).read())} if os.path.exists(prov_path) else {}
    def fire(c):
        d = fire_damage(c)
        return "none" if not d else "no fires line" if d == ["no fires line"] else f"FIRE ({', '.join(d)})"
    print("\nchunk | start -> end date | population start -> end | days/s | developed area R C I | abandoned lots | fire | random fires")
    for c in chunks:
        area = {k: 0 for k in "RCI"}
        for x0, z0, x1, z1, state, *_ in c["lots"]:
            if state in (2, 3) and (x0, z0) in kind_at:
                area[kind_at[(x0, z0)]] += (x1 - x0 + 1) * (z1 - z0 + 1)
        c["area"] = area
        b, e = c["states"].get("begin", ("?", -1)), c["states"].get("end", ("?", -1))
        env = runs.get(c["name"], (None, None))[1]
        print(f"{c['path']} | {b[0]} -> {e[0]} | {b[1]} -> {e[1]} | {c['days'].group(2) if c['days'] else '?'}"
              f"{' (paused time: not comparable)' if fire(c).startswith('FIRE') else ''} | "
              f"{area['R']} {area['C']} {area['I']} | {c['decline'].group(5) if c['decline'] else '?'}{' | SIMDAYS GAVE UP' if c['gave_up'] else ''} | {fire(c)} | "
              + ("not recorded" if env is None else "off (SC4_NORANDOMFIRE=1)" if "SC4_NORANDOMFIRE=1" in env else "on"))
        use = [sum(layout.get("consumption", {}).get(l[8], (0, 0))[k] for l in c["lots"] if l[4] in (2, 3, 4)) for k in (0, 1)]
        cap, p = layout.get("capacity", {}), c["power"]
        print(f"      power: produced {p.group(1) if p else '?'} demand {p.group(3) if p else '?'}, built lots' sum {use[0]} of rated {cap.get('power', '?')}; "
              f"{len(c['plants'])} plants, worst wear {max((w for _, w, _ in c['plants']), default=0):.3f} condition {min((k for _, _, k in c['plants']), default=0):.3f}; "
              f"water: built lots' sum {use[1]} of rated {cap.get('water', '?')}; idle filler {c['profile'].get('agent cSC4PropDeveloper 6695681a', '?')} ms/day")
        if garbage_line(c):
            print("      " + garbage_line(c))
    print()

    # the hold's proof: its name, its length, and no speed mod (the run's provenance line, else the mods.conf given)
    want = layout["years_per_chunk"] * 365
    days = int(last["days"].group(1)) if last["days"] else None
    if last["name"] in runs:
        speed = (not any(m.startswith("fastcheetah") for m in runs[last["name"]][0]), f"provenance mods [{' '.join(runs[last['name']][0])}]")
    elif a.mods:
        speed = (not any(l.startswith("fastcheetah") for l in open(a.mods)), f"no provenance line for {last['name']}; {a.mods}")
    else:
        speed = (False, f"no provenance line for {last['name']} and no --mods")
    proof = [(last["name"].startswith("hold"), f"log named {last['name']}"), (days is not None and days >= want, f"{days} of {want} simulated days"),
             (not last["gave_up"], "simdays gave up" if last["gave_up"] else "simdays finished"), speed]
    judge("0 hold proof", all(ok for ok, _ in proof), "; ".join(("" if ok else "NOT: ") + text for ok, text in proof)
          + f"; days per second {last['days'].group(2) if last['days'] else '?'}"
          + (f" with a {fire(last)}: paused time, not comparable" if fire(last).startswith("FIRE") else f" (fire: {fire(last)})"))
    burnt_logs = [f"{c['name']}: {', '.join(fire_damage(c))}" for c in chunks if fire_damage(c)]
    judge("0 fires", not burnt_logs, f"{len(chunks)} logs (the hold included), fire damage or no fires line in {len(burnt_logs)}"
          + "".join("\n      " + b for b in burnt_logs))
    begin, end = last["states"].get("begin", ("?", -1))[1], last["states"].get("end", ("?", -1))[1]
    judge("1 population hold", begin > 0 and end >= 0.95 * begin, f"{begin} -> {end} ({100.0 * end / begin if begin > 0 else 0:.1f}%)")
    zoned = layout["zoned_cells"]
    total, done = sum(zoned.values()), sum(last["area"].values())
    share = done / total if total else 0
    real = sum(really.values())
    share_real = done / real if real else 0   # judged on the cells the zone tool really zoned (Russell 2026-12-17)
    judge("1b fill", real > 0 and share_real >= a.fill, f"{100 * share:.1f}% of {total} planned zoned cells developed (threshold {100 * a.fill:.0f}% of the cells really zoned); " +
          ", ".join(f"{k} {100.0 * last['area'][k] / zoned[k]:.1f}%" for k in "RCI" if zoned[k]) +
          f"; of the {sum(really.values())} cells really zoned {100.0 * done / max(sum(really.values()), 1):.1f}% (" +
          ", ".join(f"{k} {100.0 * last['area'][k] / really[k]:.1f}%" for k in "RCI" if really[k]) + ")")
    for q in layout["quarters"]:
        cells = sum((r[4] - r[2] + 1) * (r[5] - r[3] + 1) for r in layout["zonerects"] if r[1] == q["name"])
        built = sum((x1 - x0 + 1) * (z1 - z0 + 1) for x0, z0, x1, z1, s, *_ in last["lots"] if s in (2, 3) and quarter_at.get((x0, z0)) == q["name"])
        print(f"      quarter {q['name']} ({q['kind']}, blocks {q['block'][0]}x{q['block'][1]}): {100.0 * built / cells:.1f}% of {cells} planned cells developed")
    path = [last["profile"].get(f"traffic state {n}") for n in (17, 18)]
    if not last["profile"]:
        judge("2 path search", False, "no simprofile rows (run with SC4_SIMPROFILE=1)")
    else:
        judge("2 path search", sum(v or 0 for v in path) >= a.floor, f"states 17+18 = {sum(v or 0 for v in path):.3f} ms/day (17: {path[0]}, 18: {path[1]}; floor {a.floor})")
    if last["split"]:
        c, r, u, bus, sub = (int(v) for v in last["split"].groups())
        judge("2b routed", c > 0 and r >= a.routed * c, f"commuters {c}, routed {r} ({100.0 * r / c if c else 0:.1f}%, threshold {100 * a.routed:.0f}%), "
              f"unrouted {u}, bus {bus}, subway {sub}" + ("" if bus + sub else "  (no transit trip: see the cellconn lines of the build log for the stops' connections)"))
    else:
        judge("2b routed", False, "no modesplit line")
    grown = [l for l in last["lots"] if (l[0], l[1]) in kind_at]
    placed_lots = [l for l in last["lots"] if (l[0], l[1]) not in kind_at and (l[0], l[1]) in plopped]
    other = len(last["lots"]) - len(grown) - len(placed_lots)
    built, abandoned = sum(l[4] in (2, 3, 4) for l in grown), sum(l[4] == 4 for l in grown)
    d = last["decline"]
    judge("3 abandonment", built > 0 and abandoned <= 0.05 * built,
          f"{abandoned} abandoned of {built} developed grown lots ({100.0 * abandoned / built if built else 0:.1f}%, limit 5%); not counted: "
          f"{len(placed_lots)} placed lots, {other} lots neither zoned nor placed" + (f"; the decline line counts every lot: {d.group(5)} of "
          f"{int(d.group(3)) + int(d.group(4)) + int(d.group(5))}" if d else "; no decline line"))
    districts = layout.get("districts", [])
    if districts:      # a tile: no district may fail alone, hidden by the others (plan revision 1 acceptance); with each one's fill
        inside = lambda d, x, z: d["rect"][0] <= x <= d["rect"][2] and d["rect"][1] <= z <= d["rect"][3]
        rows, worst = [], 0.0
        for d in districts:
            mine = [l for l in grown if inside(d, l[0], l[1])]
            b, gone = sum(l[4] in (2, 3, 4) for l in mine), sum(l[4] == 4 for l in mine)
            cells = sum((r[4] - r[2] + 1) * (r[5] - r[3] + 1) for r in layout["zonerects"] if inside(d, r[2], r[3]))
            area = sum((l[2] - l[0] + 1) * (l[3] - l[1] + 1) for l in mine if l[4] in (2, 3))
            worst = max(worst, gone / b if b else 1.0)
            rows.append(f"district {d['name']}: {gone} abandoned of {b} developed grown lots ({100.0 * gone / b if b else 0:.1f}%); "
                        f"fill {100.0 * area / cells if cells else 0:.1f}% of {cells} planned cells")
        judge("3b abandonment per district", worst <= a.district_limit, f"worst {100 * worst:.1f}% (limit {100 * a.district_limit:.0f}% in every district; "
              "a district with no developed lot fails)" + "".join("\n      " + r for r in rows))
    if last["reasons"]:
        pairs = [p.split(":") for p in last["reasons"].group(1).split()]
        print("      vacate reasons: " + (", ".join(f"{REASON.get(int(k), k)} {n}" for k, n in pairs) or "none"))
    gone = {}
    for l in grown:
        if l[4] == 4:
            row = gone.setdefault(kind_at[(l[0], l[1])], [0, 0])
            row[0] += 1
            row[1] += l[7] == 0
    if gone:
        print("      abandoned lots by zone: " + ", ".join(f"{k} {gone[k][0]} ({gone[k][1]} without water)" for k in "RCI" if k in gone))
    homes_by = {w: [sum(1 for l in grown if l[9] == w and l[4] == s and kind_at[(l[0], l[1])] == "R") for s in (4, 2, 3)] for w in (1, 2, 3)}
    if any(v[0] for v in homes_by.values()):
        print("      abandoned residential lots by wealth (abandoned / occupied / livable): " +
              ", ".join(f"R{'$' * w} {v[0]} / {v[1]} / {v[2]}" for w, v in homes_by.items()))
    burnt = [l for l in last["lots"] if l[4] == 6]
    if burnt:
        first = next((c["path"] for c in chunks if any(l[4] == 6 for l in c["lots"])), "?")
        print(f"      burnt lots (state 6): {len(burnt)}, first in {first}; cells " + " ".join(f"{l[0]},{l[1]}..{l[2]},{l[3]}" for l in burnt[:12]))
    if last["developers"]:
        print("      developer: tracts above / below its desirability threshold (growth / decline list), demand")
        for m in re.finditer(r"(\w+):(\d+)/(\d+) d(-?\d+)", last["developers"].group(1)):
            print(f"        {DEVELOPER.get(m.group(1), m.group(1)):16} {m.group(2):>4} / {m.group(3):>4}  demand {m.group(4)}")
    developed = [l for l in grown if l[4] in (2, 3)]
    dark = [l for l in developed if l[5] == 1 and l[6] == 0]
    dry = [l for l in developed if l[7] == 0]
    has_water = bool(last["lots"]) and all(l[7] is not None for l in last["lots"])   # every lot, not any: a mixed or partial log fails
    p = last["power"]
    judge("4 power", bool(developed) and not dark and bool(p) and int(p.group(1)) >= int(p.group(3)),
          f"{len(dark)} of {len(developed)} developed grown lots need power and have none; plants " +
          (f"produced {p.group(1)} consumed {p.group(2)} demand {p.group(3)}" if p else "not reported") + f"; first {dark[:3]}")
    judge("4 water", has_water and bool(developed) and not dry,
          f"{len(dry)} of {len(developed)} developed grown lots without water" + (f", x {min(l[0] for l in dry)}..{max(l[2] for l in dry)} z "
          f"{min(l[1] for l in dry)}..{max(l[3] for l in dry)} (a pipe row cut by a burnt lot leaves the far side dry)" if dry else "") + f"; first {dry[:3]}" if has_water else "lotsrect has no water field (not the bench build)")
    thirsty = lambda l: layout.get("consumption", {}).get(l[8], (0, 0))[1] > 0
    p_dark = [l for l in placed_lots if l[5] == 1 and l[6] == 0]
    p_dry = [l for l in placed_lots if thirsty(l) and l[7] == 0]
    role = {v["building"]: k for k, v in layout["lots"].items()}
    cells = lambda rows: " ".join(f"{role.get(l[8], l[8])} {l[0]},{l[1]}" for l in rows[:12])
    judge("4 placed lots", has_water and len(placed_lots) == len(plopped) and not p_dark and not p_dry,   # every lot the build placed is found
          f"{len(placed_lots)} placed lots found ({len(plopped)} placed by the build): {sum(l[5] == 1 for l in placed_lots)} need power, {len(p_dark)} of them "
          f"without it{': ' + cells(p_dark) if p_dark else ''}; {sum(thirsty(l) for l in placed_lots)} consume water, {len(p_dry)} of them without it"
          f"{': ' + cells(p_dry) if p_dry else ''}" + ("" if has_water else "; lotsrect has no water field (not the bench build)"))
    homes = [((l[0] + l[2] + 1) / 2.0, (l[1] + l[3] + 1) / 2.0) for l in developed if kind_at[(l[0], l[1])] == "R"]
    for service, radius in layout["radius_cells"].items():
        near = sum(1 for hx, hz in homes if any((hx - cx) ** 2 + (hz - cz) ** 2 <= radius * radius for cx, cz in centres.get(service, [])))
        judge(f"5 coverage {service}", bool(homes) and near >= 0.8 * len(homes),
              f"{near} of {len(homes)} developed residential lots within {radius} cells of {len(centres.get(service, []))} buildings")
    if a.mods:
        allowed = allowed_mods(layout.get("size", "medium"), a.growth)
        lines = [l.strip() for l in open(a.mods) if l.strip()]
        judge("6 mods", all(l.split("=")[0] in allowed for l in lines), f"{' '.join(lines)}" +
              (f"; save sha256 {hashlib.sha256(open(a.save, 'rb').read()).hexdigest()}" if a.save else ""))
    else:
        judge("6 mods", False, "no --mods given")
    text = open(last["path"], errors="replace").read()
    if layout.get("triprect"):      # information: the seam-side block's trips; "dest" is the trip's far end as triprect prints it
        x0, z0, x1, z1 = layout["triprect"]
        section = re.search(rf"scenario \d+: triprect {x0} {z0} {x1} {z1}\s(.*?)^triprect {x0},{z0}\.\.{x1},{z1}: (\d+) lots", text, re.S | re.M)
        if section:
            trips = [(int(n), int(x), int(z), float(length)) for n, x, z, length in TRIP.findall(section.group(1))]
            home = next((d for d in districts if d["rect"][0] <= x0 <= d["rect"][2] and d["rect"][1] <= z0 <= d["rect"][3]), None)
            away = sum(n for n, x, z, _ in trips if home and not (home["rect"][0] <= x <= home["rect"][2] and home["rect"][1] <= z <= home["rect"][3]))
            total = sum(t[0] for t in trips)
            print(f"INFO  seam-side block {x0},{z0}..{x1},{z1} ({home['name'] if home else '?'}): {section.group(2)} lots, {len(trips)} trips, {total} commuters, "
                  f"{away} ({100.0 * away / total if total else 0:.1f}%) with a far end in another district; longest trip {max((t[3] for t in trips), default=0):.1f}")
        else:
            print(f"INFO  seam-side block {x0},{z0}..{x1},{z1}: no triprect section in {last['path']}")
    freight, probe = re.search(r"modesplit \S*: .*? freight (\d+)", text), FREIGHT.search(text)
    if freight or probe:      # information: freight trips end only on neighbour connections and seaports (TrafficSimulator.cpp)
        print(f"INFO  freight: {freight.group(1) if freight else '?'} freight trips (modesplit); {probe.group(1) if probe else '?'} freight destination cells (freightprobe)")
    if layout.get("options", {}).get("funding") == "max":      # judged: every checkpoint (each chunk, the hold included) reports every department at its maximum
        gaps = [(c["name"],) + funding_gap(c["funding"], c["funded"]) for c in chunks]
        judge("funding at the checkpoints", all(ok for _, ok, _ in gaps), f"{len(gaps)} logs, {sum(not ok for _, ok, _ in gaps)} with a department below its maximum or no summary"
              + "".join(f"\n      {n}: {d}" for n, ok, d in gaps if not ok))
    with_funding = [c for c in chunks if c["funding"]]
    if with_funding:      # information (layout revision 3): the departments' funding at the end of the last log that reports it
        c = with_funding[-1]
        rows = [r for r in c["funding"] if r[0] == "report"] or c["funding"]
        print("\n".join(funding_lines(rows[-len({r[1] for r in rows}):], [f for f in c["funded"] if f[0] == rows[0][0]], c["path"])))
    with_taxes = [c for c in chunks if any(r[0] == "report" for r in c["taxes"])]
    if with_taxes:      # information (layout option --taxes): the tax rates, in percent, at the end of the last log that reports them
        rows = [r for r in with_taxes[-1]["taxes"] if r[0] == "report"][-12:]
        print("INFO  taxes (" + with_taxes[-1]["path"] + "): " + ", ".join(f"{name} {rate}%" for _, _, name, rate, _ in rows))
    caps = CAP.findall(text)
    if caps:      # information: a demand whose cap ratio is high is held down by its cap (relief: property 0x27812840 buildings)
        print(f"INFO  demandcaps: {len(caps)} demands; cap ratio > 0: " + (", ".join(f"{k} {c} (supply {float(sp):.0f}, demand {float(dm):.0f})"
              for k, _, sp, dm, _, c in caps if float(c) > 0) or "none"))
    elif layout.get("options", {}).get("demandcaps"):
        print(f"INFO  demandcaps: no lines in {last['path']} (the binary has no demandcaps verb, or the script stopped there)")
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
