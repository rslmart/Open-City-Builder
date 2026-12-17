#!/usr/bin/env python3
"""Self-test of b2check.py's fire and funding judgements: small altered log excerpts, parsed with the checker's own chunk()."""
import os
import tempfile
import unittest

import b2check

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


if __name__ == "__main__":
    unittest.main()
