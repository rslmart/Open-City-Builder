#!/bin/bash
# The simulation thread's game scenarios (built-in mod "simthread", OCB-P5 slice 1): runs the game, so it is not part of
# scripts/run_tests.sh. Each case opens one city from a copy of a save, in its own sandbox under $OUT, and checks the log.
#   lockstep  SC4_FIXEDSTEP=1: the serial path and the lockstep thread (SC4_SIMTHREAD_LOCKSTEP=1) simulate 10 days and save;
#             the two saves must be equal ($SAVEDIFF A B, exit 0 when equal; default cmp, which also compares the thumbnail)
#   threaded  normal mode at cheetah: simdays 30 and wait-days 10 pass, the log says "simthread: on", the perflog has worker
#             tick lines and simcounters lines; then savecity
#   reload    the threaded save opened with the mod on and with it off, and the serial (mod-off) save opened with it on:
#             wait-days 5 passes in each
#   modal     with the thread running at cheetah, no day passes under a modal dialog (gamedelay 3000)
#   vulkan    with SC4_RENDERER=vulkan (Linux), the log says "simthread: off (Vulkan renderer"; skipped where there is no Vulkan
# Usage: GAME=bin CONTENTS=<folder with GameData/> DOCS=<folder holding "SimCity 4"> SAVE=city.sc4 REG="region" TILE=X,Z
#        OUT=dir [MODS=$'key=1\n...'] [WRAP="python3 run_capped.py --timeout 1800 --mem-mb 16000 --"] [SAVEDIFF=cmd]
#        scripts/tests/simthread_scenarios.sh [CASE...]
# The sandboxes are deleted at the end, pass or fail; logs and saves stay in $OUT/<case>.
set -u
: "${GAME:?}" "${CONTENTS:?}" "${DOCS:?}" "${SAVE:?}" "${REG:?}" "${TILE:?}" "${OUT:?}"
MODS=${MODS:-}; WRAP=${WRAP:-}; SAVEDIFF=${SAVEDIFF:-cmp -s}
CASES=("$@"); [ ${#CASES[@]} -eq 0 ] && CASES=(lockstep threaded reload modal vulkan)
mkdir -p "$OUT"; FAILED=0
fail() { echo "FAIL $1: $2"; FAILED=1; }
OPEN=$(printf 'wait-region 8000\nmove 512 384\nwait 500\nopen-city @%s\nwait-city 180000\nexpect-city\nadvisorpopups 0\nframes 30\n' "$TILE")

# run NAME SAVEFILE EXTRAMODS SCRIPTBODY [ENV...]: one game run; leaves $OUT/NAME/{run.log,run.perf,city.sc4,rc}
run() {
  local name=$1 save=$2 extra=$3 body=$4; shift 4
  local o="$OUT/$name" d="$OUT/$name/docs"
  rm -rf "$o"; mkdir -p "$d"; cp -R "$DOCS/SimCity 4" "$d/"
  printf '%s\n%s\n' "$MODS" "$extra" > "$d/mods.conf"
  local city="$d/SimCity 4/Regions/$REG/City - New City.sc4"
  rm -f "$d/SimCity 4/Regions/$REG/"City*.sc4; cp "$save" "$city"
  printf '%s\n%s\nquit\n' "$OPEN" "$body" > "$o/script.txt"
  ( cd "$o" && env -i HOME="$HOME" PATH="$PATH" TZ=UTC SC4_DOCUMENTS="$d" SC4_REGION="$REG" SC4_GAME_CONTENTS="$CONTENTS" \
      SC4_NORANDOMFIRE=1 SC4_PERFLOG="$o/run.perf" "$@" $WRAP "$GAME" -intro:off --script "$o/script.txt" > "$o/run.log" 2> "$o/run.err" )
  echo $? > "$o/rc"
  [ -f "$city" ] && cp "$city" "$o/city.sc4"
  case $body in *savecity*)   # a save that failed or went to another file name leaves the input here, equal in every run
    grep -q '^savecity: saved' "$o/run.log" || fail "$name" "savecity did not say saved"
    cmp -s "$save" "$o/city.sc4" && fail "$name" "the save is the untouched input (does the city have a name?)" ;;
  esac
  rm -rf "$d"
}
rc() { cat "$OUT/$1/rc"; }

for c in "${CASES[@]}"; do
  case $c in
  lockstep)
    run lockstep-serial "$SAVE" "" $'simspeed 2\nsimdays 10\nsavecity' SC4_FIXEDSTEP=1
    run lockstep-thread "$SAVE" "simthread=1" $'simspeed 2\nsimdays 10\nsavecity' SC4_FIXEDSTEP=1 SC4_SIMTHREAD_LOCKSTEP=1
    [ "$(rc lockstep-serial)" = 0 ] && [ "$(rc lockstep-thread)" = 0 ] || fail lockstep "a run failed (rc $(rc lockstep-serial) / $(rc lockstep-thread))"
    grep -q "simthread: on (lockstep test mode)" "$OUT/lockstep-thread/run.log" || fail lockstep "the thread did not run in lockstep"
    $SAVEDIFF "$OUT/lockstep-serial/city.sc4" "$OUT/lockstep-thread/city.sc4" || fail lockstep "the saves differ" ;;
  threaded)
    run threaded "$SAVE" "simthread=1" $'simspeed 2\nsimprofile reset\nsimdays 30\nwait-days 10\nsimprofile\nsavecity' SC4_RENDERER=gl
    [ "$(rc threaded)" = 0 ] || fail threaded "rc $(rc threaded)"
    grep -q "^simthread: on$" "$OUT/threaded/run.log" || fail threaded "no \"simthread: on\" in the log"
    grep -q "simthread tick:" "$OUT/threaded/run.perf" || fail threaded "no worker tick lines in the perflog"
    grep -q "simcounters: simdays" "$OUT/threaded/run.perf" && grep -q "simcounters: wait-days" "$OUT/threaded/run.perf" || fail threaded "no simcounters lines" ;;
  reload)
    [ -f "$OUT/threaded/city.sc4" ] || run threaded "$SAVE" "simthread=1" $'simspeed 2\nsimdays 30\nsavecity'
    [ -f "$OUT/lockstep-serial/city.sc4" ] || run lockstep-serial "$SAVE" "" $'simspeed 2\nsimdays 10\nsavecity' SC4_FIXEDSTEP=1
    run reload-thread-on "$OUT/threaded/city.sc4" "simthread=1" $'simspeed 2\nwait-days 5'
    run reload-thread-off "$OUT/threaded/city.sc4" "" $'simspeed 2\nwait-days 5'
    run reload-serial-on "$OUT/lockstep-serial/city.sc4" "simthread=1" $'simspeed 2\nwait-days 5'
    for r in reload-thread-on reload-thread-off reload-serial-on; do [ "$(rc $r)" = 0 ] || fail reload "$r rc $(rc $r)"; done ;;
  modal)
    run modal "$SAVE" "simthread=1" $'simspeed 2\nwait-days 2\nsimprofile reset\ngamedelay 3000\nsimprofile'
    [ "$(rc modal)" = 0 ] || fail modal "rc $(rc modal)"
    grep "^simprofile:" "$OUT/modal/run.log" | tail -1 | grep -q "^simprofile: 0 days" || fail modal "days passed under the dialog: $(grep '^simprofile:' "$OUT/modal/run.log" | tail -1)" ;;
  vulkan)
    if [ "$(uname -s)" = Darwin ]; then echo "SKIP vulkan: no Vulkan driver on macOS"; continue; fi
    run vulkan "$SAVE" "simthread=1" $'frames 30' SC4_RENDERER=vulkan
    grep -q "simthread: off (Vulkan renderer" "$OUT/vulkan/run.log" || fail vulkan "no Vulkan off line (renderer: $(grep -m1 '^renderer' "$OUT/vulkan/run.log"))" ;;
  *) fail "$c" "unknown case" ;;
  esac
done
[ $FAILED = 0 ] && echo "simthread scenarios: all passed"
exit $FAILED
