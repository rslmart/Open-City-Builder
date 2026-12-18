#!/usr/bin/env python3
"""OCB-D2 fire plugin: a plugin DAT that stops the simulator's random fires (reads GameData, writes only the path given).

  d2fireplugin.py GAMEDATA_DIR --dump                 the flammability simulator's tunables as shipped (read-only)
  d2fireplugin.py GAMEDATA_DIR OUT.dat [--chance 0]   OUT.dat: that one exemplar, with the random-fire chance and the hotspot
                                                      fire curve set to --chance percent (0: no random fire ever starts)

The tunables exemplar is {type 0x6534284a, group 0xe7e2c2db, instance 0xa8f41ee3} ("Flammability Simulator", SimCity_1.dat);
cSC4FlammabilitySimulator::TryRandomFirestart (native/src/sc4/cSC4FlammabilitySimulator.cpp) rolls once a pass (every 40 days):
  roll = uniform [0, 100); roll < 0x29b4013e (random fire chance %, shipped 5.0) and a random lot exists: a fire on a random lot;
  otherwise at a hotspot (a merged flammable area of weight >= 40) when roll < the curve 0x29b4013d (weight -> chance %, pairs
  x0 y0 x1 y1 ..., shipped 40 -> 7, 50 -> 15, 70 -> 20, 100 -> 25); no curve property: no hotspot fire.
Two properties therefore carry the whole chance: this writes the shipped exemplar with 0x29b4013e = CHANCE and every y of the
curve 0x29b4013d = CHANCE (0: neither path can fire, `roll < 0` is never true; a plugin replaces the whole exemplar of its
key, so everything else is copied byte for byte). The DAT is a DBPF 1.0 / index 7.0 file with the one exemplar, uncompressed.
It is for a disposable Plugins folder of a sandbox ($SC4_DOCUMENTS/SimCity 4/Plugins in OCB); this script refuses a path under
GameData or under a real user folder.
"""
import glob
import os
import struct
import sys
import time

sys.path[:0] = [os.path.dirname(os.path.abspath(__file__)),
                os.environ.get("OCB_BENCH", os.path.expanduser("~/Personal/Open-City-Builder/plans/open-city-builder/ocb-bench"))]
from lots import entries, T_EXEMPLAR  # noqa: E402

KEY = (T_EXEMPLAR, 0xE7E2C2DB, 0xA8F41EE3)
P_CHANCE, P_CURVE = 0x29B4013E, 0x29B4013D
NAMES = {0x00000010: "ExemplarType", 0x00000020: "name", 0x29B40134: "civic factor", 0x29B4013B: "no-water factor",
         0x29B4013C: "{hotspot threshold, merge distance, min weight}", 0x29B4013D: "fire curve (weight, chance %)",
         0x29B4013E: "random fire chance %", 0xC9B40128: "ordinance / weather factor"}
FLOAT = 0x900
REAL_HOMES = [os.path.expanduser(p) for p in ("~/Library/Application Support/Open City Builder", "~/SimCity 4", "~/Documents/Aspyr",
                                              "~/Documents/SimCity 4", "~/.local/share/open-city-builder")]


def find(gamedata):
    """(file, decompressed exemplar bytes) of KEY: the last file in name order that holds it, as the game's own mount order has it."""
    found = None
    for path in sorted(glob.glob(os.path.join(gamedata, "*.dat"))):
        for t, g, inst, data in entries(path):
            if (t, g, inst) == KEY:
                found = (path, data)
    if not found:
        sys.exit(f"d2fireplugin: {KEY[0]:08x} {KEY[1]:08x} {KEY[2]:08x} is not in {gamedata}")
    return found


def walk(data):
    """The properties of a binary exemplar ("EQZB1###"): (id, value type, repeated, offset of the first value, count, text)."""
    if data[:4] not in (b"EQZB", b"CQZB") or data[4:8] != b"1###":
        sys.exit("d2fireplugin: not a binary exemplar")
    count, i, out = struct.unpack_from("<I", data, 20)[0], 24, []
    for _ in range(count):
        pid, vtype, key = struct.unpack_from("<IHH", data, i); i += 8
        if vtype == 0xC00:
            n = struct.unpack_from("<I", data, i + 1)[0]
            out.append((pid, vtype, False, i + 5, n, data[i + 5:i + 5 + n].decode("latin-1")))
            i += 5 + n
            continue
        width = {0x100: 1, 0x200: 2, 0x300: 4, 0x700: 4, 0x800: 8, 0x900: 4, 0xB00: 1}[vtype]
        if key == 0x80:
            n = struct.unpack_from("<I", data, i + 1)[0]
            out.append((pid, vtype, True, i + 5, n, None))
            i += 5 + n * width
        else:
            out.append((pid, vtype, False, i + 1, 1, None))
            i += 1 + width
    return out


def values(data, prop):
    pid, vtype, _, at, n, text = prop
    if text is not None:
        return text
    fmt = {0x100: "B", 0x200: "H", 0x300: "I", 0x700: "i", 0x800: "q", 0x900: "f", 0xB00: "?"}[vtype]
    return list(struct.unpack_from("<" + fmt * n, data, at))


def patch(data, chance):
    out = bytearray(data)
    seen = set()
    for prop in walk(data):
        pid, vtype, _, at, n, _ = prop
        if pid == P_CHANCE:
            assert vtype == FLOAT and n == 1
            struct.pack_into("<f", out, at, chance)
            seen.add(pid)
        elif pid == P_CURVE:
            assert vtype == FLOAT and n % 2 == 0
            for k in range(1, n, 2):          # (x, y) pairs: the y of each
                struct.pack_into("<f", out, at + 4 * k, chance)
            seen.add(pid)
    assert seen == {P_CHANCE, P_CURVE}, f"properties missing from the exemplar: {sorted(hex(p) for p in {P_CHANCE, P_CURVE} - seen)}"
    return bytes(out)


def dbpf(key, data):
    """A DBPF 1.0 file (index 7.0, 20-byte entries) holding one uncompressed resource."""
    now = int(time.time())
    header = bytearray(96)
    header[0:4] = b"DBPF"
    struct.pack_into("<II", header, 4, 1, 0)
    struct.pack_into("<II", header, 0x18, now, now)
    offset = 96 + len(data)
    struct.pack_into("<IIIIIII", header, 0x20, 7, 1, offset, 20, 0, 0, 0)
    struct.pack_into("<I", header, 0x3C, 0)
    return bytes(header) + data + struct.pack("<IIIII", key[0], key[1], key[2], 96, len(data))


def refuse_path(out, gamedata):
    real = os.path.realpath(out)
    for forbidden in [os.path.realpath(gamedata)] + [os.path.realpath(p) for p in REAL_HOMES]:
        if real == forbidden or real.startswith(forbidden + os.sep):
            sys.exit(f"d2fireplugin: refusing to write {out}: it is under {forbidden}")


def main() -> int:
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    chance = float(sys.argv[sys.argv.index("--chance") + 1]) if "--chance" in sys.argv else 0.0
    if "--chance" in sys.argv:
        args.remove(sys.argv[sys.argv.index("--chance") + 1])
    if not args or (("--dump" not in sys.argv) and len(args) != 2) or len(args) > 2:
        sys.exit(__doc__)
    path, data = find(args[0])
    print(f"exemplar {KEY[0]:08x} {KEY[1]:08x} {KEY[2]:08x} in {path} ({len(data)} bytes)")
    for prop in walk(data):
        print(f"  {prop[0]:08x} {NAMES.get(prop[0], ''):<48} {values(data, prop)}")
    if "--dump" in sys.argv:
        return 0
    refuse_path(args[1], args[0])
    new = patch(data, chance)
    os.makedirs(os.path.dirname(os.path.abspath(args[1])), exist_ok=True)
    with open(args[1], "wb") as f:
        f.write(dbpf(KEY, new))
    # read back through the same reader the catalogue uses: the one exemplar, only the two properties changed
    (t, g, i, back), = entries(args[1])
    assert (t, g, i) == KEY and back == new and len(back) == len(data)
    assert [p[:5] for p in walk(back)] == [p[:5] for p in walk(data)]
    changed = [p[0] for p in walk(data) if values(data, p) != values(back, next(q for q in walk(back) if q[0] == p[0]))]
    assert sorted(changed) == sorted([P_CHANCE, P_CURVE] if chance != 5.0 else []), changed
    print(f"wrote {args[1]} ({os.path.getsize(args[1])} bytes): chance and curve y values = {chance}")
    for prop in walk(back):
        if prop[0] in (P_CHANCE, P_CURVE):
            print(f"  {prop[0]:08x} {NAMES[prop[0]]:<48} {values(back, prop)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
