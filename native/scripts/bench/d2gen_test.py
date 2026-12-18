#!/usr/bin/env python3
"""Self-test of d2gen.py and d2fireplugin.py: a synthetic catalogue (no game data), the generated scripts' geometry, the plugin DAT's
bytes. python3 d2gen_test.py (the catalogue's rail key is checked too when SC4_GAME_CONTENTS or the lab copy is there)."""
import atexit
import collections
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

import b2gen
import d2fireplugin
import d2gen
from lots import entries

HERE = os.path.dirname(os.path.abspath(__file__))


def row(name, lot, size, **more):
    return {"name": name, "building": lot, "lot": lot, "size": size, **more}


def catalogue():
    plain = lambda n, lot, size, **m: row(n, lot, size, **m)
    return {"services": {"elementary": [plain("larger_elementary", "00000001", [3, 4])], "high": [plain("large-high-school", "00000002", [4, 6])],
                         "health": [plain("LargeMedicalCenter", "00000003", [4, 3])], "police": [plain("DeluxePrecinct", "00000004", [3, 4])],
                         "fire": [plain("4engineStationHouse", "00000005", [3, 2])]},
            "power": [plain("HydrogenPowerPlant", "00000006", [5, 5], output=50000), plain("WastetoEnergy", "00000007", [4, 4], output=5000)],
            "water": [plain("WaterPumpingStation_1F49", "00000008", [1, 1], output=20000)], "transit": {"bus": [plain("BusStation", "00000009", [1, 1])], "subway": []},
            "parks": [plain("Plaza3", "0000000a", [1, 1])],
            "rail": [plain("PassengerRailStation", "0000000b", [2, 3], kind="passenger"), plain("FreightRailStation", "0000000c", [3, 2], kind="freight"),
                     plain("LightRailStation", "0000000d", [3, 1], kind="light"), plain("LightRailSubway", "0000000e", [3, 1], kind="light"),
                     plain("MonorailStation", "0000000f", [3, 1], kind="monorail")],
            "plop": [f"{i:08x}" for i in range(1, 16)]}


def generate(*options):
    d = tempfile.mkdtemp()
    atexit.register(shutil.rmtree, d, ignore_errors=True)
    ex = os.path.join(d, "ex.json")
    json.dump(catalogue(), open(ex, "w"))
    sys.argv = ["d2gen.py", "city", d, ex, *options]
    assert d2gen.main() == 0
    return d, ex


def cells(line):
    w = line.split("#")[0].split()
    t, x1, z1, x2, z2 = (int(v) for v in w[1:6])
    c = {(x, z) for x in range(min(x1, x2), max(x1, x2) + 1) for z in range(min(z1, z2), max(z1, z2) + 1)}
    return t, c | ({(x, z - 1) if z1 == z2 else (x - 1, z) for x, z in c} if t == b2gen.AVENUE else set())   # an avenue's second lane: z-1 east-west, x-1 north-south


class City(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir, cls.ex = generate()
        cls.build = open(os.path.join(cls.dir, "build.txt")).read().splitlines()

    def test_no_zone_on_a_network_and_rail_shares_no_cell(self):
        zone, net = {}, collections.defaultdict(set)
        for line in self.build:
            w = line.split("#")[0].split()
            if w and w[0] == "netline" and int(w[1]) != b2gen.PIPE:
                for c in cells(line)[1]:
                    net[c].add(int(w[1]))
            if w and w[0] == "zonerect":
                for x in range(int(w[2]), int(w[4]) + 1):
                    for z in range(int(w[3]), int(w[5]) + 1):
                        self.assertNotIn((x, z), zone, "two zones overlap")
                        zone[(x, z)] = 1
        self.assertFalse(set(zone) & set(net))
        # the only crossings are the verified kinds (S1 probe): rail x road, rail x avenue, light rail x street
        verified = ({d2gen.RAIL, b2gen.ROAD}, {d2gen.RAIL, b2gen.AVENUE}, {d2gen.LIGHT, b2gen.STREET})
        self.assertFalse([c for c, t in net.items() if {d2gen.RAIL, d2gen.LIGHT} & t and len(t) > 1 and t not in verified], "rail or light rail crossing another network unverified")
        self.assertEqual({1, 8} & {t for ts in net.values() for t in ts}, {1, 8})

    def networks(self):
        net = collections.defaultdict(set)
        for line in self.build:
            w = line.split("#")[0].split()
            if w and w[0] == "netline" and int(w[1]) != b2gen.PIPE:
                for c in cells(line)[1]:
                    net[c].add(int(w[1]))
        return net

    def test_station_rect_matches_the_games_centre_rule(self):
        # literal values from GetLotCenterAndCellCoverage (ViewInputControlPlaceLot.cpp:770): odd size c-n/2..c+n/2, even c+1-n/2..c+n/2
        self.assertEqual(d2gen.station_rect([2, 3], 66, 17, 3), (65, 17, 67, 18))
        self.assertEqual(d2gen.station_rect([3, 1], 40, 24, 3), (40, 23, 40, 25))

    def stations(self):
        """(kind, lot, x, z, facing, rect, rail side) for every station placelot of build.txt, the rect from d2gen.station_rect."""
        size = {r["lot"]: (r["kind"], r["size"]) for r in catalogue()["rail"]}
        out = []
        for line in self.build:
            w = line.split("#")[0].split()
            if w and w[0] == "placelot" and w[1] in size:
                self.assertEqual(len(w), 5, f"a station without an exact cell and facing: {line}")
                kind, x, z, f = size[w[1]][0], int(w[2]), int(w[3]), int(w[4])
                rail = next(s[4] for s in d2gen.STATIONS if s[:4] == (kind, x, z, f))
                out.append((kind, w[1], x, z, f, d2gen.station_rect(size[w[1]][1], x, z, f), rail))
        self.assertEqual(sorted(s[0] for s in out), ["freight", "light", "light", "passenger", "passenger"])
        return out

    def test_stations_reach_a_road_and_no_power_line_crosses_them(self):
        # power: buildings and zoned cells wire a radius-2 neighbourhood (PowerSimulator.cpp UpdateWireBits ~505-522); no line may cross a station
        roads = {c for c, t in self.networks().items() if t & {b2gen.ROAD, b2gen.STREET, b2gen.AVENUE}}
        poles = set()
        for line in self.build:
            w = line.split("#")[0].split()
            if w and w[0] == "powerline":
                x0, z0, x1, z1 = map(int, w[1:5])
                poles |= {(x, z) for x in range(min(x0, x1), max(x0, x1) + 1) for z in range(min(z0, z1), max(z0, z1) + 1)}
        for kind, _, _, _, _, (x0, z0, x1, z1), _ in self.stations():
            rect = {(x, z) for x in range(x0, x1 + 1) for z in range(z0, z1 + 1)}
            self.assertFalse(rect & poles, f"a power line crosses the {kind} station {(x0, z0, x1, z1)}")
            ring = {(x + dx, z + dz) for x, z in rect for dx, dz in ((1, 0), (-1, 0), (0, 1), (0, -1))} - rect
            self.assertTrue(ring & roads, f"the {kind} station {(x0, z0, x1, z1)} touches no road, street or avenue")

    def test_station_edges_hold_their_networks(self):
        """A passenger / freight station has rail along its whole rail side and none on its cells; a light-rail station has the line on
        every cell and beyond both short ends (the facing's sides), and only there; every front (the facing's side) touches a road."""
        net = self.networks()
        road = lambda c: bool(net.get(c, set()) & {b2gen.ROAD, b2gen.STREET, b2gen.AVENUE})
        for kind, lot, x, z, f, rect, rail in self.stations():
            x0, z0, x1, z1 = rect
            own = [(cx, cz) for cx in range(x0, x1 + 1) for cz in range(z0, z1 + 1)]
            front = d2gen.side_cells(rect, d2gen.FACE[f])
            self.assertTrue(any(road(c) for c in front), f"{kind} at {x},{z} facing {f}: no road on its front")
            if kind == "light":
                ends = "NS" if f in (1, 3) else "WE"
                self.assertEqual(rail, "on")
                self.assertTrue(all(net.get(c) == {d2gen.LIGHT} for c in own), f"light at {x},{z}: the line does not run through every cell")
                for side in ends:
                    self.assertTrue(all(net.get(c) == {d2gen.LIGHT} for c in d2gen.side_cells(rect, side)), f"light at {x},{z}: no line beyond its {side} end")
                for side in set("NESW") - set(ends):
                    self.assertFalse([c for c in d2gen.side_cells(rect, side) if d2gen.LIGHT in net.get(c, set())], f"light at {x},{z}: line on its long side")
            else:
                self.assertFalse([c for c in own if c in net], f"{kind} at {x},{z}: a network on its cells (the lot carries no network piece)")
                self.assertTrue(all(net.get(c) == {d2gen.RAIL} for c in d2gen.side_cells(rect, rail)), f"{kind} at {x},{z}: no rail along its {rail} side")

    def test_east_west_drags_come_first(self):
        drags = [l.split("#")[0].split() for l in self.build if l.startswith("netline") and int(l.split()[1]) != b2gen.PIPE]
        axes = ["ew" if w[3] == w[5] else "ns" for w in drags]
        self.assertNotIn("ew", axes[axes.index("ns"):], "an east-west drag after a north-south one")

    def test_rail_edge_connection_leaves_through_the_road_gap(self):
        edge = [l for l in self.build if l.startswith(f"netline {d2gen.RAIL} ") and l.split()[4] == "127"]
        self.assertEqual(len(edge), 1)
        rail = cells(edge[0])[1]
        road = set().union(*[cells(l)[1] for l in self.build if l.startswith(f"netline {b2gen.ROAD} 125 125 ") or
                              (l.startswith(f"netline {b2gen.ROAD} 125 ") and l.split()[4] == "125" and l.split()[2] == "125")])
        self.assertTrue(any(c[0] == 125 for c in rail) and not rail & road, "the rail crosses the closing road or never reaches x 125")

    def test_control_differs_by_the_freight_placelot_only(self):
        d, _ = generate("--no-freight-station")
        control = open(os.path.join(d, "build_control.txt")).read().splitlines()
        self.assertEqual([l for l in self.build if l not in control], [l for l in self.build if l.startswith("placelot 0000000c")])
        self.assertEqual(len(self.build) - len(control), 1)
        self.assertEqual([l for l in control if l not in self.build], [])

    def test_stations_in_the_script(self):
        lots = [l.split()[1] for l in self.build if l.startswith("placelot")]
        for lot, n in (("0000000b", 2), ("0000000c", 1), ("0000000d", 2)):
            self.assertEqual(lots.count(lot), n)
        self.assertNotIn("0000000e", lots)          # the subway-style light-rail station is not the tram station
        self.assertNotIn("0000000f", lots)          # no monorail in city A

    def test_the_check_accepts_every_script(self):
        mods = os.path.join(self.dir, "mods.conf")
        open(mods, "w").write("unlimitedmoney=1\n")
        probe = os.path.join(self.dir, "rprobe.txt")
        sys.argv = ["d2gen.py", "probe", probe, self.ex]
        self.assertEqual(d2gen.main(), 0)
        files = [os.path.join(self.dir, f) for f in ("build.txt", "grow.txt", "roadtest.txt")] + [probe]
        self.assertEqual(b2gen.check(json.load(open(self.ex)), mods, files, "medium-n", False), 0)
        self.assertIn("simdays 365 730000", open(probe).read())
        for kind in ("netline 1 ", "netline 8 ", "netline 9 "):
            self.assertIn(kind, open(probe).read())

    def test_catchments_and_freight_pass(self):
        """Every station reaches its end (walking catchment), each mode's pairs lie > 22 street cells apart, no industry touches rail,
        and the freight station beats the road exits for every industrial zone (d2gen.catchment_findings)."""
        layout = json.load(open(os.path.join(self.dir, "layout.json")))
        stats = []
        self.assertEqual(d2gen.catchment_findings(layout, None, stats), [])
        self.assertEqual(sorted(s.split()[0] for s in stats if "catchment" in s), ["bus"] * 4 + ["light"] * 2 + ["passenger"] * 2)
        self.assertEqual(layout["networks"], d2gen.network_lines(self.build))

    def test_bus_stops_sit_on_unzoned_corners_beside_two_streets(self):
        layout = json.load(open(os.path.join(self.dir, "layout.json")))
        zone = {(x, z) for _, _, x0, z0, x1, z1 in layout["zonerects"] for x in range(x0, x1 + 1) for z in range(z0, z1 + 1)}
        streets = {c for c, t in self.networks().items() if b2gen.STREET in t}
        for x, z, _ in d2gen.BUS_STOPS:
            self.assertNotIn((x, z), zone)
            self.assertEqual(len({(x + 1, z), (x - 1, z), (x, z + 1), (x, z - 1)} & streets), 2, f"bus stop {x},{z}")

    def test_the_old_layout_fails_the_catchment_checks(self):
        """The layout that ran with zero transit (b76e65ab) fails: no station serves either end, road freight wins."""
        old = subprocess.run(["git", "-C", HERE, "show", "b76e65ab:native/scripts/bench/d2gen.py"], capture_output=True, text=True)
        if old.returncode:
            self.skipTest("no git history")
        with tempfile.TemporaryDirectory() as d:
            open(os.path.join(d, "d2gen_old.py"), "w").write(old.stdout)
            shutil.copy(os.path.join(HERE, "b2gen.py"), d)
            json.dump(catalogue(), open(os.path.join(d, "ex.json"), "w"))
            subprocess.run([sys.executable, os.path.join(d, "d2gen_old.py"), "city", os.path.join(d, "gen"), os.path.join(d, "ex.json")], check=True, capture_output=True)
            build = open(os.path.join(d, "gen", "build.txt")).read().splitlines()
            found = d2gen.catchment_findings(json.load(open(os.path.join(d, "gen", "layout.json"))), d2gen.network_lines(build))
        self.assertTrue([f for f in found if "serves neither end" in f and f.startswith("light")])
        self.assertTrue([f for f in found if "serves neither end" in f and f.startswith("passenger")])
        self.assertTrue([f for f in found if f.startswith("industry") and "road exit" in f])

    def test_variants_b_and_c_are_hooks_only(self):
        sys.argv = ["d2gen.py", "city", self.dir, self.ex, "--variant", "B"]
        with self.assertRaises(SystemExit):
            d2gen.main()


def exemplar_bytes():
    """A binary exemplar shaped like the shipped Flammability Simulator one: a uint8, a string, uint32 x3, a float curve, floats."""
    def prop(pid, vtype, key, body):
        return struct.pack("<IHH", pid, vtype, key) + body
    rep = lambda fmt, vals: b"\0" + struct.pack("<I", len(vals)) + struct.pack("<" + fmt * len(vals), *vals)
    one = lambda fmt, v: b"\0" + struct.pack("<" + fmt, v)
    name = b"Flammability Simulator"
    props = [prop(0x10, 0x300, 0, one("I", 5)), prop(0x20, 0xC00, 0x80, b"\0" + struct.pack("<I", len(name)) + name),
             prop(0x29B40134, 0x900, 0, one("f", 1.5)), prop(0x29B4013C, 0x300, 0x80, rep("I", [54, 8, 40])),
             prop(0x29B4013D, 0x900, 0x80, rep("f", [0.0, 0.0, 39.0, 0.0, 40.0, 7.0, 100.0, 25.0])), prop(0x29B4013E, 0x900, 0, one("f", 5.0))]
    return b"EQZB1###" + struct.pack("<III", 0, 0, 0) + struct.pack("<I", len(props)) + b"".join(props)


class FirePlugin(unittest.TestCase):
    def test_patch_zeroes_the_chance_and_the_curve_only(self):
        data = exemplar_bytes()
        new = d2fireplugin.patch(data, 0.0)
        self.assertEqual(len(new), len(data))
        before, after = d2fireplugin.walk(data), d2fireplugin.walk(new)
        changed = {p[0] for p, q in zip(before, after) if d2fireplugin.values(data, p) != d2fireplugin.values(new, q)}
        self.assertEqual(changed, {d2fireplugin.P_CHANCE, d2fireplugin.P_CURVE})
        curve = next(d2fireplugin.values(new, q) for q in after if q[0] == d2fireplugin.P_CURVE)
        self.assertEqual(curve[::2], [0.0, 39.0, 40.0, 100.0])          # the weights stay
        self.assertEqual(curve[1::2], [0.0] * 4)                        # every chance is 0
        self.assertEqual(next(d2fireplugin.values(new, q) for q in after if q[0] == d2fireplugin.P_CHANCE), [0.0])

    def test_dat_reads_back_as_one_resource(self):
        data = d2fireplugin.patch(exemplar_bytes(), 0.0)
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "x.dat")
            open(path, "wb").write(d2fireplugin.dbpf(d2fireplugin.KEY, data))
            self.assertEqual(list(entries(path)), [(*d2fireplugin.KEY, data)])

    def test_refuses_gamedata_and_real_folders(self):
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(SystemExit):
                d2fireplugin.refuse_path(os.path.join(d, "Plugins", "x.dat"), d)
            d2fireplugin.refuse_path(os.path.join(tempfile.gettempdir(), "elsewhere", "x.dat"), d)
        with self.assertRaises(SystemExit):
            d2fireplugin.refuse_path(os.path.expanduser("~/Library/Application Support/Open City Builder/x.dat"), "/nonexistent")


class Catalogue(unittest.TestCase):
    def test_rail_key_on_the_real_game_data(self):
        contents = os.environ.get("SC4_GAME_CONTENTS") or os.path.expanduser("~/Games/OpenSC4Lab/Sim City 4 Deluxe Edition.app/Contents")
        gamedata = os.path.join(contents, "GameData")
        if not os.path.isdir(gamedata):
            self.skipTest("no game data")
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "ex.json")
            subprocess.run([sys.executable, "-I", os.path.join(HERE, "b2exemplars.py"), gamedata, out], check=True, capture_output=True)
            ex = json.load(open(out))
        self.assertEqual({r["kind"] for r in ex["rail"]}, {"passenger", "freight", "light", "monorail", "grand"})
        self.assertEqual([r["kind"] for r in ex["rail"] if r["name"].startswith("Ut32x20_Passenger")], ["passenger"])
        self.assertTrue(ex["jail"] and ex["treatment"])
        for r in ex["rail"]:
            self.assertIn(r["lot"], ex["plop"])


if __name__ == "__main__":
    unittest.main()
