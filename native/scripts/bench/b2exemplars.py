#!/usr/bin/env python3
"""OCB-B2 exemplar reader: what the district generator needs from the game's data (read-only).

  b2exemplars.py GAMEDATA_DIR OUT.json

Extends lots.py (same folder, or $OCB_BENCH): its DBPF / QFS / exemplar parsing, plus parent cohorts. Writes
  services   police, fire, elementary, high, health: building, lot, lot size, coverage radius (metres and cells of 16 m); schools
             and hospitals with their capacity (0x8922041b / 0x69220415, ResidentialSimulator.cpp kSchool / kHospital)
  power      plants with their rated output (property 0x27812852); water: producers with capacity (0x88ed3303); both with
             pollution [air, water, garbage, radiation] and its radii in cells, the monthly wear rate and the failure limit
  garbage    waste-to-energy plants (monthly capacity 0x48ebd0b1) and recycling centres (0x68ed1736: residents served,
             CalculateRecyclingCenterEffect; 0x88ed1059 its maximum percentage): building, lot, size, pollution and radii,
             power output, the age curve (0x8a1e07ee) and the monthly wear rate (PollutionSimulator.h)
  consumption  every building that consumes: building -> [power 0x27812854, water 0xc8ed2d84] (the demand of a lot list)
  transit    bus stop and subway station lots (occupant groups 0x1301 / 0x1302); parks: park-effect buildings (0x27812850)
  rewards    reward buildings (group 0x150B) with demand-cap relief (0x27812840: pairs of demand id, amount; ids 0x1810 R$,
             0x1820 R$$, 0x1830 R$$$, DemandSimulator.cpp), their park effect, plopped lot and exclusion id (0xea2e078b: the
             original allows one such building per city; the `placelot` verb does not enforce it, so a list may repeat one)
  rail       rail stations by kind (passenger 0x1305, freight 0x1306, light rail 0x1303, monorail 0x1307, grand 0x1300 only), each with its
             building, lot, lot size and occupant groups; light-rail stations are told from the subway-style one by its name (OCB-D2)
  jail       jails (occupant group 0x1501): building, lot, size, capacity (0x48d71ee0); treatment: buildings that clean water (water
             pollution below zero, property 0x27812851[1]): building, lot, size, pollution and radii, wear rate (OCB-D2; cities B, C)
  plop       every lot id with no growable zone type (1-9): plopped, reward and military lots alike (the mods/cheat
             check's whitelist; Russell 2026-12-17: every building allowed, everything unlocked; R/C/I still only grow)
  histogram  growable lot sizes [frontage, depth] per zone kind and growth stage, with the share of the top stage that
             fits a row 3 or 4 cells deep (plan revision 2 item 6)
Property ids are the ones the port reads (PoliceSimulator.h, FireProtectionSimulator.h, ResidentialSimulator.cpp,
PowerSimulator.h, PlumbingSimulator.h, AuraSimulator.h).
"""
import collections
import glob
import json
import os
import sys

sys.path[:0] = [os.path.dirname(os.path.abspath(__file__)),
                os.environ.get("OCB_BENCH", os.path.expanduser("~/Personal/Open-City-Builder/plans/open-city-builder/ocb-bench"))]
from lots import entries, exemplar  # noqa: E402

P_TYPE, P_NAME, P_GROUPS = 0x10, 0x20, 0xAA1DD396
P_LOT_SIZE, P_ZONES, P_STAGE = 0x88EDC790, 0x88EDC793, 0x27812837
P_OBJ0, P_OBJ1 = 0x88EDC900, 0x88EDCDFF
RADIUS = {"police": 0x48D71ED2, "fire": 0x08F55DC2, "school": 0x691B42B3, "health": 0x091B42A2}
P_POWER, P_WATER, P_PARK, P_CAP_RELIEF = 0x27812852, 0x88ED3303, 0x27812850, 0x27812840
P_EXCLUSION = 0xEA2E078B      # civic exclusion id (NativePlaceLot.cpp kCivicPropertyExclusionId): a building that already stands greys out the menu entry (one per city)
P_USES_POWER, P_USES_WATER, P_POLLUTION, P_POLLUTION_RADII, P_WEAR_RATE, P_WEAR_FAIL = 0x27812854, 0xC8ED2D84, 0x27812851, 0x68EE9764, 0xEA1CF220, 0xEA1CF222
P_SCHOOL_CAPACITY, P_HOSPITAL_CAPACITY, P_WTE, P_RECYCLING, P_RECYCLING_MAX, P_AGE_CURVE = 0x8922041B, 0x69220415, 0x48EBD0B1, 0x68ED1736, 0x88ED1059, 0x8A1E07EE
P_JAIL_CAPACITY = 0x48D71EE0
G_RAIL, G_LIGHT, G_PASSENGER, G_FREIGHT, G_MONORAIL, G_JAIL = 0x1300, 0x1303, 0x1305, 0x1306, 0x1307, 0x1501
G_REWARD, G_POLICE, G_FIRE, G_ELEMENTARY, G_HIGH, G_HEALTH, G_BUS, G_SUBWAY, G_PARK = (
    0x150B, 0x1500, 0x1502, 0x150F, 0x1510, 0x1507, 0x1301, 0x1302, 0x1006)


def load(gamedata):
    table = {}
    for path in sorted(glob.glob(os.path.join(gamedata, "*.dat"))):
        for t, g, inst, data in entries(path):
            try:
                parent, props = exemplar(data)
            except Exception:
                continue
            if parent is not None:
                table[(t, g, inst)] = (parent, props)
    return table


def main() -> int:
    gamedata, out = sys.argv[1], sys.argv[2]
    table = load(gamedata)

    def get(key, pid, depth=0):          # a property, the exemplar's own or its parent cohort's
        parent, props = table.get(key, ((0, 0, 0), {}))
        if pid in props:
            return props[pid]
        return get(parent, pid, depth + 1) if parent != (0, 0, 0) and depth < 8 else None

    lot_of = {}                          # building instance -> (lowest lot id, size), as `placelot b:` picks it
    plop, hist = [], collections.defaultdict(collections.Counter)
    for key in table:
        if get(key, P_TYPE) != [0x10]:
            continue
        zones, size = get(key, P_ZONES) or [], get(key, P_LOT_SIZE) or []
        for pid, v in table[key][1].items():
            if P_OBJ0 <= pid <= P_OBJ1 and isinstance(v, list) and len(v) > 12 and v[0] == 0:
                if v[12] not in lot_of or key[2] < lot_of[v[12]][0]:
                    lot_of[v[12]] = (key[2], size)
        if zones and not any(1 <= z <= 9 for z in zones):   # any non-growable lot (civic, reward, military...); R/C/I grow
            plop.append(f"{key[2]:08x}")
        stage = (get(key, P_STAGE) or [0])[0]
        for kind, dense in (("R", 3), ("C", 6), ("I", 9)):
            if dense in zones and len(size) == 2:
                hist[(kind, stage)][tuple(size)] += 1

    rows, consumption = collections.defaultdict(list), {}
    for key in table:
        if key[0] != 0x6534284A or get(key, P_TYPE) != [2]:
            continue
        uses = [(get(key, pid) or [0])[0] for pid in (P_USES_POWER, P_USES_WATER)]
        if any(uses):
            consumption[f"{key[2]:08x}"] = uses
        if key[2] not in lot_of:
            continue
        groups = get(key, P_GROUPS) or []
        base = {"building": f"{key[2]:08x}", "lot": f"{lot_of[key[2]][0]:08x}", "size": lot_of[key[2]][1], "name": get(key, P_NAME) or ""}

        def radius(prop):
            v = get(key, RADIUS[prop])
            capacity = get(key, P_SCHOOL_CAPACITY if prop == "school" else P_HOSPITAL_CAPACITY) if prop in ("school", "health") else None
            return ({**base, "radius_m": v[0], "radius_cells": round(v[0] / 16.0, 2)} | ({"capacity": capacity[0]} if capacity else {})
                    if v and v[0] > 0 else None)
        if G_REWARD not in groups:
            for kind, group, prop in (("police", G_POLICE, "police"), ("fire", G_FIRE, "fire"), ("elementary", G_ELEMENTARY, "school"),
                                      ("high", G_HIGH, "school"), ("health", G_HEALTH, "health")):
                if group in groups and radius(prop):
                    rows[kind].append(radius(prop))
        for kind, prop in (("power", P_POWER), ("water", P_WATER)):
            v = get(key, prop)
            if v and v[0] > 1:
                rows[kind].append({**base, "output": v[0], "pollution": get(key, P_POLLUTION), "pollution_radii": get(key, P_POLLUTION_RADII),
                                   "wear_rate": (get(key, P_WEAR_RATE) or [None])[0], "wear_fail": (get(key, P_WEAR_FAIL) or [None])[0]})
        wte, recycling = get(key, P_WTE), get(key, P_RECYCLING)
        if (wte and wte[0] > 0) or (recycling and recycling[0] > 0):
            rows["garbage"].append({**base, "wte_capacity": (wte or [0])[0], "recycling_factor": (recycling or [0])[0],
                                    "recycling_max": (get(key, P_RECYCLING_MAX) or [0])[0], "power": (get(key, P_POWER) or [0])[0],
                                    "pollution": get(key, P_POLLUTION), "pollution_radii": get(key, P_POLLUTION_RADII),
                                    "age_curve": get(key, P_AGE_CURVE), "wear_rate": (get(key, P_WEAR_RATE) or [None])[0]})
        if G_BUS in groups:
            rows["bus"].append(base)
        if G_SUBWAY in groups:
            rows["subway"].append(base)
        for kind, group in (("passenger", G_PASSENGER), ("freight", G_FREIGHT), ("light", G_LIGHT), ("monorail", G_MONORAIL)):
            if group in groups:
                rows["rail"].append({**base, "kind": kind, "groups": [f"{g:04x}" for g in groups]})
                break
        else:
            if G_RAIL in groups:      # a rail station of none of those: the grand station
                rows["rail"].append({**base, "kind": "grand", "groups": [f"{g:04x}" for g in groups]})
        if G_JAIL in groups:
            rows["jail"].append({**base, "capacity": (get(key, P_JAIL_CAPACITY) or [0])[0]})
        pollution = get(key, P_POLLUTION)
        if pollution and len(pollution) > 1 and pollution[1] < 0:
            rows["treatment"].append({**base, "pollution": pollution, "pollution_radii": get(key, P_POLLUTION_RADII),
                                      "wear_rate": (get(key, P_WEAR_RATE) or [None])[0]})
        park = get(key, P_PARK)
        if park and park[0] > 0 and G_PARK in groups and G_REWARD not in groups:
            rows["park"].append({**base, "effect": park[0], "effect_radius": park[1]})
        relief = get(key, P_CAP_RELIEF)
        if relief and G_REWARD in groups:
            rows["reward"].append({**base, "cap_relief": {f"{i:04x}": n for i, n in zip(relief[::2], relief[1::2])}, "park": park,
                                 "exclusion": [f"{v:08x}" for v in get(key, P_EXCLUSION) or []]})

    histogram, summary = {}, {}
    for (kind, stage), sizes in sorted(hist.items()):
        histogram[f"{kind}{stage}"] = {f"{w}x{d}": n for (w, d), n in sorted(sizes.items())}
    for kind in "RCI":
        top = max(s for k, s in hist if k == kind)
        sizes, total = hist[(kind, top)], sum(hist[(kind, top)].values())
        summary[kind] = {"top_stage": top, "configurations": total,
                         "fit_depth3": round(sum(n for (w, d), n in sizes.items() if d <= 3) / total, 3),
                         "fit_depth4": round(sum(n for (w, d), n in sizes.items() if d <= 4) / total, 3),
                         "fit_frontage6": round(sum(n for (w, d), n in sizes.items() if w <= 6) / total, 3)}
    result = {"gamedata": gamedata, "exemplars": len(table),
              "services": {k: sorted(rows[k], key=lambda r: r["radius_m"]) for k in ("police", "fire", "elementary", "high", "health")},
              "power": sorted(rows["power"], key=lambda r: r["output"]), "water": sorted(rows["water"], key=lambda r: r["output"]),
              "garbage": sorted(rows["garbage"], key=lambda r: r["name"]),
              "transit": {"bus": rows["bus"], "subway": rows["subway"]},
              "parks": sorted(rows["park"], key=lambda r: (r["size"], r["lot"])),
              "rewards": sorted(rows["reward"], key=lambda r: r["name"]),
              "consumption": consumption, "plop": sorted(plop), "histogram": histogram, "histogram_summary": summary,
              "rail": sorted(rows["rail"], key=lambda r: (r["kind"], r["name"])), "jail": sorted(rows["jail"], key=lambda r: r["name"]),
              "treatment": sorted(rows["treatment"], key=lambda r: r["name"])}
    with open(out, "w") as f:
        json.dump(result, f, indent=1)
    for kind, items in result["services"].items():
        print(kind + ": " + ", ".join(f"{r['name']} lot {r['lot']} {r['size']} r={r['radius_cells']}" for r in items))
    for kind in ("power", "water"):
        print(kind + ": " + ", ".join(f"{r['name']} lot {r['lot']} {r['size']} {r['output']} pollution {r['pollution']} over {r['pollution_radii']}" for r in result[kind]))
    print("garbage: " + ", ".join(f"{r['name']} lot {r['lot']} {r['size']} waste-to-energy {r['wte_capacity']} recycling {r['recycling_factor']} "
                                  f"pollution {r['pollution']} over {r['pollution_radii']}" for r in result["garbage"]))
    print("transit: " + ", ".join(f"{k} {r['name']} lot {r['lot']}" for k, v in result["transit"].items() for r in v))
    print("rail: " + ", ".join(f"{r['kind']} {r['name']} lot {r['lot']} {r['size']}" for r in result["rail"]))
    print("jail: " + ", ".join(f"{r['name']} lot {r['lot']} {r['size']} capacity {r['capacity']}" for r in result["jail"]))
    print("treatment: " + ", ".join(f"{r['name']} lot {r['lot']} {r['size']} pollution {r['pollution']}" for r in result["treatment"]))
    print("rewards: " + ", ".join(f"{r['name']} lot {r['lot']} {r['size']} {r['cap_relief']}" for r in result["rewards"]))
    print("one per city (exclusion id): " + ", ".join(f"{r['name']} {r['exclusion']}" for r in result["rewards"] if r["exclusion"]))
    print(f"parks: {len(result['parks'])}; plop lots: {len(plop)}; top-stage fit: {json.dumps(summary)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
