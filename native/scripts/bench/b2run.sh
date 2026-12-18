#!/bin/zsh
# OCB-B2 runner (the Conductor runs it; it starts the game). Everything stays under LAB, a sandbox documents folder
# per tile size; the real user folder and the Steam bundle are never touched (SC4_DOCUMENTS, SC4_GAME_CONTENTS = the lab copy).
#   b2run.sh LAB [--size medium|medium-n|large|large-n|huge-n] gen [b2gen options]   exemplars.json, gen/{build.txt,grow.txt,layout.json,roadtest.txt}
#                                               medium, medium-n: b2gen district (no options: revision 8); large, large-n: b2gen tile (2x2 districts); huge-n: b2gen tile (add --districts 4x4)
#   b2run.sh LAB [--size S] roadtest            fresh sandbox (docsroad), roadtest.txt -> runs/roadtest.log
#   b2run.sh LAB [--size S] build               fresh sandbox, build.txt -> runs/build.log, saves/built.sc4
#   b2run.sh LAB [--size S] grow NAME FROM [VAR=VALUE...]  restore saves/FROM.sc4, one growth chunk (grow.txt) -> runs/NAME.log, saves/NAME.sc4
#   b2run.sh LAB [--size S] caps CITY.sc4 [DAYS]  a copy of CITY.sc4 (a city of size S) in a fresh sandbox (docscaps), every demand's
#                                               cap ratio as loaded and after DAYS (31) days -> runs/caps.log; nothing is saved or
#                                               copied back; needs the demandcaps verb (local/b2-bench-f2-caps)
# The size is --size or SIZE (default medium). Slice 1's frozen lab ~/Games/OpenSC4Lab/ocb-bench/b2 takes no game run and no
# gen any more (the runner refuses it); the 256 tile's lab is ~/Games/OpenSC4Lab/ocb-bench/b2-256 with --size large, its layout
# revision 2 (neighbour connections: a region with empty neighbour tiles) ~/Games/OpenSC4Lab/ocb-bench/b2-256-r2 with --size large-n,
# its layout revision 3 (b2gen --funding max --utility-centre 3,4 --more-civic 1) ~/Games/OpenSC4Lab/ocb-bench/b2-256-r3, same size; its
# scripts call the funding verb and the landfill report's garbage line: GAME must be a local/b2-bench-f2-caps2 build.
# The 128x128 district with the 256 recipe's features (--size medium-n, region "OCB B2 N": the medium tile at region cell 3,3 between four
# empty medium tiles; the district takes the same options as the tile, and its one district is D00, so @D00 or no @DISTRICT; the
# --size is passed to b2gen district and sets its region): gen with
#   --connect S,E --relief Zoo_,ConventionCtr,StockExchange --relief-blocks AreaControlTower+RadioStation --funding max --more-civic 1 --demandcaps 1
# Zoo_ (8x8; R$ R$$ R$$$ caps) takes the industrial quarter's civic block, ConventionCtr (6x9; CO$$ CO$$$) and StockExchange (3x4; CO$$$)
# stand in its band beside the plants, and the Radio Station + Control Tower window (R$$, I-M) opens 3x2 industrial blocks, as in the 256's
# D01. Left out: AdvResearchCenter (7x6, I-HT cap; the band beside 5 reactors, the waste-to-energy plant, the Convention Center and the
# Stock Exchange has no room for it: it fits only in place of one of those two), the 256's second stadium (the civic block takes one big
# lot: Zoo_ or MnrLgStadium), and --utility-centre (not offered on a district:
# one waste-to-energy plant stands in the band, no recycling). Both lanes of each edge avenue face one neighbour city: 2 distinct cities
# (S, E), so Commercial Connections get 20,000 x log2(2) (the 256 tile has 4). A medium-n city is judged by b2check.py as large-n is.
# The 512x512 tile (slice 3; --size huge-n, region "OCB B2 512 N": the 512 tile at region cell 4,4 of a 16-pixel config.bmp between sixteen
# empty medium tiles, four along each side, one per 128 of edge, so each district's two edge avenues face one neighbour city: 8 distinct
# cities on the S and E sides; mods unlimitedmoney + hugecities, fastcheetah in growth chunks): the 256 recipe on each 2x2 block of
# districts (--relief-modulo 2: a district name Dxy applies to every district whose x and y are congruent to its, modulo 2) plus CO$$
# relief per block, Court House (CO$$ 20,000, 3x3) in D00 and TV Station (CO$$ 10,000, 3x3) in D11, in the industrial quarters' bands;
# gen with
#   --districts 4x4 --connect S,E --relief-modulo 2 --relief Zoo_@D00,MnrLgStadium@D11,ConventionCtr@D10,StockExchange@D10,AdvResearchCenter@D01,CourtHouse@D00,TVStation@D11
#   --relief-blocks AreaControlTower+RadioStation@D01 --funding max --utility-centre 3,4 --more-civic 1
# Every reward carries a one-per-city exclusion id (0xea2e078b, b2exemplars.py; the `placelot` verb does not enforce it), so the 4 copies
# of each relief building are duplicates of the original's one-per-city rewards (Russell 2026-12-18: allowed). b2check.py judges the 16
# districts' abandonment and, for huge-n, that all 32 neighbour connections were made (16 per side) and face 8 distinct cities.
# The hold test is `FAST=0 b2run.sh LAB grow hold c06`; b2check.py takes the logs (the hold last) and runs/provenance.txt.
# The accepted slice-2 run (~/Games/OpenSC4Lab/ocb-bench/b2-256-r3f, --size large-n, region "OCB B2 256 N"): gen with
#   --connect S,E --relief Zoo_@D00,MnrLgStadium@D11,ConventionCtr@D10,StockExchange@D10,AdvResearchCenter@D01
#   --relief-blocks AreaControlTower+RadioStation@D01 --funding max --utility-centre 3,4 --more-civic 1
# with GAME the binary branch local/b2-bench-f2-caps3 (d135a06b); then build, nine 5-year growth chunks c01..c09 (`grow c01 built`,
# `grow c02 c01`, ... `grow c09 c08`, FAST=1) and the hold from c09 (`FAST=0 grow hold c09`). "45 years" is the requested simulated
# days (9 x 5 x 365): the calendar dates run January 2000 to December 2048 before the hold. Check:
#   b2check.py gen/layout.json runs/build.log runs/c01.log ... runs/c09.log runs/hold.log --mods docs/mods.conf --save saves/hold.sc4
# b2check.py judges fire damage in every log (a missing fires line fails) and, with --funding max in the layout, every
# department at its maximum in the build and at every checkpoint; b2check_test.py is its self-test (python3 b2check_test.py).
# Environment: GAME (default: this worktree's native/build/sc4_game_macos_arm64; a run stops if it is not an executable),
# FAST=1|0 (fastcheetah amount 10 in mods.conf; 0 for the hold test), TIMEOUT seconds (roadtest 600, build 1800, grow 3600),
# MEM_MB (16000). SC4_NETDEBUG=1 in the environment makes the network tool name the failed step of a drag in runs/NAME.time.
# Every game run has SC4_NORANDOMFIRE=1 (no random fire starts: a fire pauses the simulator and spoils days per second;
# DECISIONS 2026-12-17), first passes the mods / cheat check (b2gen.py check), and appends binary, script and save hashes,
# the mods and the environment to runs/provenance.txt; gen appends the generator's commit, its options and exemplars.json's
# hash. A game run that fails (exit code, timeout, memory cap) stops the runner with that code: no city file is copied.
set -eu
LAB=${1:?lab dir}; shift
SIZE=${SIZE:-medium}; [[ ${1:-} == --size ]] && { SIZE=${2:?size}; shift 2; }
CMD=${1:?gen|roadtest|build|grow|caps}; shift
case $SIZE in medium) REGION="OCB B2" ;; medium-n) REGION="OCB B2 N" ;; large) REGION="OCB B2 256" ;; large-n) REGION="OCB B2 256 N" ;;
  huge-n) REGION="OCB B2 512 N" ;;
  *) echo "unknown size $SIZE (medium, medium-n, large, large-n, huge-n)" >&2; exit 2 ;; esac   # b2gen.py REGIONS
HERE=${0:A:h}
GAME=${GAME:-${HERE:h:h}/build/sc4_game_macos_arm64}
CONTENTS="$HOME/Games/OpenSC4Lab/Sim City 4 Deluxe Edition.app/Contents"
CAP=~/Personal/OpenSC4/authentic/tools/run_capped.py
FAST=${FAST:-1}; MEM_MB=${MEM_MB:-16000}
[[ $LAB == $HOME/Games/OpenSC4Lab/* ]] || { echo "LAB must be under ~/Games/OpenSC4Lab" >&2; exit 2; }
[[ ${LAB:A} != ${HOME:A}/Games/OpenSC4Lab/ocb-bench/b2 ]] || { echo "ocb-bench/b2 is slice 1's frozen lab: use another LAB (ocb-bench/b2-256)" >&2; exit 2; }
case $CMD in gen) ;; roadtest|build|grow|caps)
  [[ -f $GAME && -x $GAME ]] || { echo "no game binary at $GAME: set GAME=/path/to/sc4_game_macos_arm64" >&2; exit 2; } ;;
*) echo "unknown command $CMD" >&2; exit 2 ;;
esac
mkdir -p "$LAB/gen" "$LAB/runs" "$LAB/saves" "$LAB/work"
sha() { shasum -a 256 "$1" | cut -d' ' -f1; }
note() { echo "$(date -u +%FT%TZ) $*" >> "$LAB/runs/provenance.txt"; }
city() { print -l "$1/SimCity 4/Regions/$2"/City*.sc4(N) | head -1; }
play() {   # play NAME DOCS REGION SCRIPT TIMEOUT [VAR=VALUE...]
  local name=$1 docs=$2 region=$3 script=$4 timeout=$5 rc=0; shift 5
  note "$name: game $(sha "$GAME") script $(sha "$script") mods [$(tr '\n' ' ' < "$docs/mods.conf")] env [SC4_NORANDOMFIRE=1 $*]"
  ( cd "$LAB" && env SC4_DOCUMENTS="$docs" SC4_REGION="$region" SC4_GAME_CONTENTS="$CONTENTS" SC4_SIMPROFILE=1 SC4_NORANDOMFIRE=1 "$@" \
      /usr/bin/time -l python3 "$CAP" --timeout "$timeout" --mem-mb "$MEM_MB" -- "$GAME" -intro:off --script "$script" ) \
      > "$LAB/runs/$name.log" 2> "$LAB/runs/$name.time" || rc=$?
  # Known limit (OCB-B2 slice 3): closing a 512 city crashes OCB at quit (SIGSEGV in cSC4City::Shutdown's message pump,
  # REPORT_B2 "512 close crash"). A crash after the script saved the city (savecity: saved, then citystate saved as the
  # last report before quit) still counts: the city file was complete before the crash.
  if (( rc == 139 )) && grep -q '^savecity: saved' "$LAB/runs/$name.log" && tail -3 "$LAB/runs/$name.log" | grep -q '^citystate saved'; then
    note "$name: exit 139 at quit after the city was saved (known 512 close crash); accepted"; rc=0
  fi
  if (( rc )); then
    note "$name: exit $rc"
    echo "$name: the game run failed (exit $rc); see runs/$name.log and runs/$name.time. Nothing was copied." >&2
    exit $rc
  fi
}
case $CMD in
gen)
  python3 "$HERE/b2exemplars.py" "$CONTENTS/GameData" "$LAB/exemplars.json"
  python3 "$HERE/b2gen.py" $([[ $SIZE == medium* ]] && echo district || echo tile) --size $SIZE "$LAB/gen" "$LAB/exemplars.json" "$@"
  COMMIT=$(git -C "$HERE" rev-parse HEAD)$(git -C "$HERE" diff-index --quiet HEAD -- || echo -dirty)      # dirty: a tracked file differs
  note "gen: generator $COMMIT size $SIZE flags [$*] exemplars $(sha "$LAB/exemplars.json") build $(sha "$LAB/gen/build.txt") grow $(sha "$LAB/gen/grow.txt") layout $(sha "$LAB/gen/layout.json")" ;;
roadtest)
  D="$LAB/docsroad"; [[ -z $(city "$D" "$REGION") ]] || { echo "a city exists in $D: move the folder away first" >&2; exit 3; }
  python3 "$HERE/b2gen.py" sandbox "$D" --size $SIZE
  python3 "$HERE/b2gen.py" check "$LAB/exemplars.json" "$D/mods.conf" "$LAB/gen/roadtest.txt" --size $SIZE
  play roadtest "$D" "$REGION" "$LAB/gen/roadtest.txt" "${TIMEOUT:-600}"
  python3 "$HERE/b2check.py" roads "$LAB/runs/roadtest.log" ;;
build)
  D="$LAB/docs"; [[ -z $(city "$D" "$REGION") ]] || { echo "a city exists in $D: move the folder away first" >&2; exit 3; }
  python3 "$HERE/b2gen.py" sandbox "$D" --size $SIZE
  python3 "$HERE/b2gen.py" check "$LAB/exemplars.json" "$D/mods.conf" "$LAB/gen/build.txt" "$LAB/gen/grow.txt" --size $SIZE
  play build "$D" "$REGION" "$LAB/gen/build.txt" "${TIMEOUT:-1800}"
  C=$(city "$D" "$REGION"); [[ -n $C ]] || { echo "no city file was saved; see runs/build.log" >&2; exit 4; }
  cp "$C" "$LAB/saves/built.sc4"; note "build: $C sha256 $(sha "$C")"
  python3 "$HERE/b2check.py" "$LAB/gen/layout.json" "$LAB/runs/build.log" ;;
grow)
  NAME=${1:?name}; FROM=${2:?from}; shift 2; D="$LAB/docs"
  C=$(city "$D" "$REGION"); [[ -n $C ]] || { echo "no city in $D: run build first" >&2; exit 3; }
  python3 "$HERE/b2gen.py" sandbox "$D" --size $SIZE $([[ $FAST == 1 ]] && echo --fast)
  python3 "$HERE/b2gen.py" check "$LAB/exemplars.json" "$D/mods.conf" "$LAB/gen/grow.txt" --size $SIZE $([[ $FAST == 1 ]] && echo --growth)
  cp "$LAB/saves/$FROM.sc4" "$C"
  play "$NAME" "$D" "$REGION" "$LAB/gen/grow.txt" "${TIMEOUT:-3600}" "$@"
  cp "$C" "$LAB/saves/$NAME.sc4"; note "$NAME: from $FROM $(sha "$LAB/saves/$FROM.sc4") -> $(sha "$C")"
  echo "$NAME: save sha256 $(sha "$C")"; grep -E "^(citystate|simdays:|simprofile: [0-9]|decline: lots)" "$LAB/runs/$NAME.log" || true ;;
caps)
  FROM=${1:?city file}; DAYS=${2:-31}; D="$LAB/docscaps"
  [[ -f $FROM ]] || { echo "no city file $FROM" >&2; exit 3; }
  [[ -z $(city "$D" "$REGION") ]] || { echo "a city exists in $D: move the folder away first" >&2; exit 3; }
  [[ -f $LAB/exemplars.json ]] || python3 "$HERE/b2exemplars.py" "$CONTENTS/GameData" "$LAB/exemplars.json" > /dev/null
  python3 "$HERE/b2gen.py" sandbox "$D" --size $SIZE
  python3 "$HERE/b2gen.py" caps "$LAB/gen/caps.txt" --size $SIZE --days "$DAYS"
  python3 "$HERE/b2gen.py" check "$LAB/exemplars.json" "$D/mods.conf" "$LAB/gen/caps.txt" --size $SIZE
  cp "$FROM" "$D/SimCity 4/Regions/$REGION/City - caps.sc4"; note "caps: a copy of $FROM $(sha "$FROM")"
  play caps "$D" "$REGION" "$LAB/gen/caps.txt" "${TIMEOUT:-900}"
  grep -E "^(citystate|demandcaps|simdays:)" "$LAB/runs/caps.log" || true ;;
esac
