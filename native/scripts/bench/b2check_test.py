#!/usr/bin/env python3
"""Self-test of b2check.py's fire and funding judgements: small altered log excerpts, parsed with the checker's own chunk()."""
import os
import tempfile
import unittest

import b2check
import b2gen

FIRES = "fires: {b} burning, phase {p}, severity 0, cause {c}, damaged {d}, toast {t}, ongoing {o}\n"
ROW = 'funding report: department 09188f42 "{n}" group 6a357b7f funding 120.0% -> {f}% max 120.0% buildings 40 local {f}-{f}% -> {f}-{f}% raised 0\n'
SUMMARY = "funding report: 2 departments, 0 changed, {below} below their maximum\n"


def parsed(text):
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "c01.log")
        open(path, "w").write(text)
        return b2check.chunk(path)


def funding(first, second, below):
    return ROW.format(n="Health", f=first) + ROW.format(n="Education", f=second) + SUMMARY.format(below=below)


class Fire(unittest.TestCase):
    def test_clean(self):
        self.assertEqual(b2check.fire_damage(parsed(FIRES.format(b=0, p=0, c=0, d=0, t=0, o=0))), [])

    def test_cause_alone_is_allowed(self):      # the accepted run's c09
        self.assertEqual(b2check.fire_damage(parsed(FIRES.format(b=0, p=0, c=2, d=0, t=0, o=0))), [])

    def test_damaged_chunk_fails(self):
        self.assertEqual(b2check.fire_damage(parsed(FIRES.format(b=0, p=0, c=2, d=3, t=0, o=0))), ["damaged 3"])

    def test_phase_burning_toast_ongoing_fail(self):
        for kw, want in (({"b": 1}, "burning 1"), ({"p": 2}, "phase 2"), ({"t": 1}, "toast 1"), ({"o": 4}, "ongoing 4")):
            args = {**dict(b=0, p=0, c=0, d=0, t=0, o=0), **kw}
            self.assertEqual(b2check.fire_damage(parsed(FIRES.format(**args))), [want])

    def test_missing_fires_line_fails(self):
        self.assertEqual(b2check.fire_damage(parsed("citystate begin: date x day 1 funds 0 population 0\n")), ["no fires line"])


class Funding(unittest.TestCase):
    def gap(self, text):
        c = parsed(text)
        return b2check.funding_gap(c["funding"], c["funded"])

    def test_all_at_maximum_passes(self):
        self.assertTrue(self.gap(funding("120.0", "120.0", 0))[0])

    def test_department_below_maximum_fails(self):
        ok, detail = self.gap(funding("120.0", "100.0", 1))
        self.assertFalse(ok)
        self.assertIn("Education", detail)

    def test_rows_below_even_if_summary_claims_none_fails(self):
        self.assertFalse(self.gap(funding("120.0", "100.0", 0))[0])

    def test_missing_summary_fails(self):
        self.assertFalse(self.gap("nothing here\n")[0])

    def test_incomplete_rows_fail(self):
        self.assertFalse(self.gap(ROW.format(n="Health", f="120.0") + SUMMARY.format(below=0))[0])


TAXROWS = "".join(f"taxes report: type {i} {n} 8.0%\n" for i, n in enumerate(("R$", "R$$", "R$$$", "CS$", "CS$$", "CS$$$", "CO$$", "CO$$$", "I-ag", "I-dirty", "I-mfg", "I-HT")))


class Taxes(unittest.TestCase):
    """The taxes verb's lines (bench --taxes): the checker reads them as information and they leave the funding judgement alone."""
    def test_report_rows_and_set_rows_parse(self):
        c = parsed("taxes R: type 0 R$ 9.0% -> 8.0%\n" + TAXROWS)
        self.assertEqual(len(c["taxes"]), 13)
        self.assertEqual(c["taxes"][0], ("R", "0", "R$", "9.0", "8.0"))
        self.assertEqual(c["taxes"][-1], ("report", "11", "I-HT", "8.0", ""))

    def test_funding_unaffected(self):
        c = parsed(funding("120.0", "120.0", 0) + TAXROWS + "taxes: usage taxes report | taxes R|C|I|all RATE (percent)\n")
        self.assertTrue(b2check.funding_gap(c["funding"], c["funded"])[0])

    def test_generator_lines(self):
        self.assertEqual(b2gen.tax_lines(""), [])
        self.assertEqual(b2gen.tax_lines("R=8.0,I=9"), ["taxes R 8.0", "taxes I 9.0"])
        with self.assertRaises(SystemExit):
            b2gen.tax_lines("X=8")


CONNECTED = "netline 6 63,1 -> 63,127: neighbor connection possible (type 8 at {x},{z} side 0), failure 0, city connections {a} -> {b}\n"


class MediumNeighbours(unittest.TestCase):
    """The 128x128 district with neighbours (--size medium-n): the checker judges it as it judges large-n (nothing in it depends on the
    size but the mods list); the generator's region gives both lanes of each avenue one neighbour city."""
    def test_mods_as_medium_and_large_n(self):
        self.assertEqual(b2gen.allowed_mods("medium-n", True), b2gen.allowed_mods("large-n", True))
        self.assertEqual(b2gen.allowed_mods("medium-n"), {"unlimitedmoney"})

    def test_connections_per_side_of_a_128_city(self):
        text = "".join(CONNECTED.format(x=x, z=z, a=n, b=n + 1) for n, (x, z) in enumerate([(1, 128), (2, 128), (63, 128), (64, 128)]))
        text += "".join(CONNECTED.format(x=x, z=z, a=n, b=n + 1) for n, (x, z) in enumerate([(128, 1), (128, 2), (128, 63), (128, 64)], 4))
        made = b2check.connections(text)
        self.assertEqual((made["S"], made["E"], made["missing"]), ([4, 4], [4, 4], 0))

    def test_each_side_faces_one_empty_city(self):
        south = {b2gen.region_city_at("medium-n", 3 + x // 64, 3 + 128 // 64) for x in (1, 2, 63, 64)}
        east = {b2gen.region_city_at("medium-n", 3 + 128 // 64, 3 + z // 64) for z in (1, 2, 63, 64)}
        self.assertEqual((south, east), ({(3, 5, 2)}, {(5, 3, 2)}))
        self.assertEqual(b2gen.region_city_at("medium-n", 3, 3), (3, 3, 2))    # our own tile
        self.assertIsNone(b2gen.region_city_at("medium-n", 5, 5))              # the corners stay black


class HugeNeighbours(unittest.TestCase):
    """The 512 tile with neighbours (--size huge-n, slice 3): hugecities allowed, four empty medium tiles along each side, both lanes of
    every edge avenue facing one of them (8 distinct cities on S and E), and the connections a criterion."""
    def conns(self):
        out = []
        for side in "SE":
            for d in range(4):
                for lane in (1, 2, 63, 64):
                    c = 128 * d + lane
                    cx, cz = (c, 512) if side == "S" else (512, c)
                    out.append({"side": side, "cell": [cx, cz], "city": list(b2gen.region_city_at("huge-n", 4 + cx // 64, 4 + cz // 64) or []) or None})
        return out

    def test_mods_add_hugecities_only(self):
        for size in ("512", "huge-n"):
            self.assertEqual(b2gen.allowed_mods(size), {"unlimitedmoney", "hugecities"})
        self.assertEqual(b2gen.allowed_mods("huge-n", True), {"unlimitedmoney", "hugecities", "fastcheetah", "fastcheetah.amount"})
        self.assertEqual(b2gen.allowed_mods("large-n", True), {"unlimitedmoney", "fastcheetah", "fastcheetah.amount"})

    def test_region_is_symmetric_with_four_neighbours_a_side(self):
        side, ours = b2gen.REGIONS["huge-n"][1], b2gen.region_city_at("huge-n", 4, 4)
        self.assertEqual(ours, (4, 4, 8))
        mirror = {(side - x - s, z, s) for x, z, s in b2gen.NEIGHBOURS["huge-n"]}
        self.assertEqual(mirror, set(b2gen.NEIGHBOURS["huge-n"]))                      # flipped in x: the same region
        self.assertEqual(len(b2gen.NEIGHBOURS["huge-n"]), 1 + 16)
        self.assertIsNone(b2gen.region_city_at("huge-n", 2, 2))                          # the corners stay black

    def test_connections_face_eight_distinct_cities(self):
        conns = self.conns()
        self.assertEqual(len({tuple(c["city"]) for c in conns}), 8)
        self.assertEqual(len(conns), 32)      # 8 avenue drags a side, two lanes each: the log shows [8, 16] per side
        self.assertTrue(b2check.connections_gap({"S": [8, 16], "E": [8, 16], "missing": 0}, conns)[0])
        self.assertFalse(b2check.connections_gap({"S": [8, 16], "E": [7, 14], "missing": 0}, conns)[0])     # a drag made no connection
        self.assertFalse(b2check.connections_gap({"S": [8, 16], "E": [8, 16], "missing": 1}, conns)[0])     # one reported missing
        self.assertFalse(b2check.connections_gap({"S": [8, 16], "E": [8, 16], "missing": 0}, conns[:-1] + [{**conns[-1], "city": None}])[0])   # a cell faces no city
        self.assertFalse(b2check.connections_gap({"S": [8, 16], "E": [8, 16], "missing": 0}, [c for c in conns if c["city"] != conns[0]["city"]])[0])   # 7 cities


if __name__ == "__main__":
    unittest.main()
