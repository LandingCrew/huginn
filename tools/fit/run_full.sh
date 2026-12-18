#!/usr/bin/env bash
# The full fit pipeline of tools/fit/README.md ("Run order") on every selection log, with the
# synthetic decisions of synth.py and the weight bounds of bounds.csv, at Idle priority, into one
# work directory. Ends with honest.py (the honest yardstick) and export.py, which writes
# <work>/bootstrap.json: a scratch bootstrap, never configs/ (export.py takes a file name in the
# work directory only).
#
# usage: tools/fit/run_full.sh <work dir> [--char ID] [--skse DIR] [--spec NAME] [--stop-after N] [--dry-run]
#   <work dir>      created if missing; must be outside the repository (common.work_dir refuses it too)
#   --char ID       fit one character's decisions (v3load.py --char; b is per character). Default:
#                   every character in the logs (export.py then warns that b mixes them). synth.py
#                   reads every character's moments either way.
#   --skse DIR      where the logs and Huginn_All.csv are (default: <Documents>/My Games/Skyrim.INI/SKSE)
#   --spec NAME     the spec export.py writes (default: export.py's, theta + b + recent_<family>)
#   --stop-after N  run steps 1..N only (step 1 is v3load.py --list: a check that reads the logs and
#                   writes nothing but its listing)
#   --dry-run       print every step's command, run none
#
# Steps (each logs to <work>/run_full_<NN>_<name>.log, with its time):
#    1 v3load --list    every character and launch (a check; writes v3load_list.txt)
#    2 v3load           v3.pkl (all logs, oldest first; --char if given)
#    3 synth            synth.pkl from every log and the dump (all characters' moments)
#    4 audit, sensors, sensors2, evidence   on the log alone (no synthetic decisions: they audit sensors)
#    5 cv picks         cv_picks.pkl / .txt                      } from here on: HUGINN_FIT_SYNTH=synth.pkl
#    6 pairs            pairs.txt                                } and HUGINN_FIT_BOUNDS=on
#    7 drift            drift_picks_three.txt
#    8 gradcheck        the gradient on the free parameters (prints)
#    9 curve            curve_encumbrance.json
#   10 honest           one process per HONEST_DEFAULT spec in parallel, then one run naming all
#                       four to combine (the caches): honest_picks.txt
#   11 export           bootstrap.json (--curve curve_encumbrance.json --forms Huginn_All.csv)
#
# Expected time: step 1 took 196 s on the 2026-12-06 logs (10 files, 35,037 decisions, the mage's
# 3,620 picks). The rest is inferred, not measured end to end: steps 2-4 about 3 min each; cv
# picks one to three hours (README: half an hour on 1,865 picks, without synthetic decisions);
# honest, four specs in parallel, two to five hours (its cost grows with the square of the picks:
# 30-40 min per spec on 1,865); drift, curve and export minutes to half an hour. Plan on a night.
# The R6 fit is one character's (--char FEFD1B039AC78799, the mage).
#
# The GPU (README, "The GPU"): HUGINN_FIT_GPU=on puts every fit's loss on the GPU through CuPy.
# Measured on the 2026-12-11 logs (8,779 picks, 4,994 synthetic decisions): the whole run in
# about an hour (cv picks 559 s, curve 990 s, honest 1,285 s, export 40 s), where the host was
# on course for days (cv picks about 30 min per theta spec). With it on, the script defaults
# OPENBLAS_NUM_THREADS to 1 (the host's work is then small: 16 threads per process at Idle
# priority stalled it, refits 3 to 10 times slower) and CUPY_GPU_MEMORY_LIMIT to 22% per process
# (honest's four processes otherwise grew their memory pools past the card: 11 GB spilled into
# shared system memory and the refits slowed tenfold); a value already set is kept.
#
# Idle priority: the shell sets its own Windows priority class to Idle first; every process it
# starts afterwards inherits it (CreateProcess: a child of an Idle process is Idle).
set -euo pipefail

winpath() { pwd -W 2>/dev/null || pwd; }   # Git Bash: C:/... (what python and the env vars get)
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && winpath)"
REPO="$(cd "$HERE/../.." && winpath)"
PY="${PYTHON:-python}"

WORK=""; CHAR=""; SPEC=""; STOP=99; DRY=0
SKSE="${USERPROFILE:-$HOME}/Documents/My Games/Skyrim.INI/SKSE"
while [ $# -gt 0 ]; do
    case "$1" in
        --char) CHAR="$2"; shift 2 ;;
        --skse) SKSE="$2"; shift 2 ;;
        --spec) SPEC="$2"; shift 2 ;;
        --stop-after) STOP="$2"; shift 2 ;;
        --dry-run) DRY=1; shift ;;
        -h|--help) sed -n '2,40p' "$0"; exit 0 ;;
        -*) echo "unknown option $1" >&2; exit 2 ;;
        *) [ -z "$WORK" ] || { echo "one work directory" >&2; exit 2; }; WORK="$1"; shift ;;
    esac
done
[ -n "$WORK" ] || { echo "usage: $0 <work dir> [--char ID] [--skse DIR] [--spec NAME] [--stop-after N] [--dry-run]" >&2; exit 2; }
[ "$DRY" = 1 ] || mkdir -p "$WORK"
[ ! -d "$WORK" ] || WORK="$(cd "$WORK" && winpath)"
shopt -s nocasematch
case "$WORK/" in
    "$REPO"/*) echo "work directory $WORK is inside the repository: use a scratch directory" >&2; exit 2 ;;
esac

[ -d "$SKSE" ] || { echo "no directory $SKSE (--skse)" >&2; exit 2; }
SKSE="$(cd "$SKSE" && winpath)"
# every rotated part (Huginn_Selections_v3-<launch stamp>-<n>.jsonl: the plugin numbers a
# launch's parts 1, 2, ... at 64 MB each), oldest first: by the stamp, which sorts by time, then
# by the part number as a number; then the current file
LOGS=()
while IFS= read -r f; do LOGS+=("$f"); done < <(
    for f in "$SKSE"/Huginn_Selections_v3-*-*-*.jsonl; do
        [ -e "$f" ] || continue
        b="${f##*/}"
        if [[ "$b" =~ ^Huginn_Selections_v3-([0-9]{8}-[0-9]{6})-([0-9]+)\.jsonl$ ]]; then
            printf '%s %09d %s\n' "${BASH_REMATCH[1]}" "$((10#${BASH_REMATCH[2]}))" "$f"
        fi
    done | sort | cut -d' ' -f3-)
[ -f "$SKSE/Huginn_Selections_v3.jsonl" ] && LOGS+=("$SKSE/Huginn_Selections_v3.jsonl")
[ ${#LOGS[@]} -gt 0 ] || { echo "no Huginn_Selections_v3*.jsonl in $SKSE" >&2; exit 2; }
DUMP="$SKSE/Huginn_All.csv"
[ -f "$DUMP" ] || { echo "no $DUMP: run hg dump all in game" >&2; exit 2; }

export HUGINN_FIT_WORK="$WORK"
unset HUGINN_FIT_SYNTH HUGINN_FIT_BOUNDS
case "${HUGINN_FIT_GPU:-off}" in
    on|auto)
        export OPENBLAS_NUM_THREADS="${OPENBLAS_NUM_THREADS:-1}"
        export CUPY_GPU_MEMORY_LIMIT="${CUPY_GPU_MEMORY_LIMIT:-22%}" ;;
esac
[ ! -d "$WORK" ] || cd "$WORK"

if [ "$DRY" = 0 ] && [ -r "/proc/$$/winpid" ]; then
    WINPID="$(cat "/proc/$$/winpid")"
    powershell -NoProfile -Command "(Get-Process -Id $WINPID).PriorityClass = 'Idle'" \
        || echo "WARNING: could not set Idle priority" >&2
fi

STEP=0
step() {   # step <name> <command...>: run it (or print it) with its log and time
    local name="$1"; shift
    STEP=$((STEP + 1))
    if [ "$STEP" -gt "$STOP" ]; then
        return 0
    fi
    local log; log="$(printf 'run_full_%02d_%s.log' "$STEP" "$name")"
    if [ "$DRY" = 1 ]; then
        printf '[%2d %s] HUGINN_FIT_SYNTH=%s HUGINN_FIT_BOUNDS=%s' "$STEP" "$name" "${HUGINN_FIT_SYNTH:-}" "${HUGINN_FIT_BOUNDS:-}"
        printf ' %q' "$@"; printf '\n'
        return 0
    fi
    echo "[$(date '+%H:%M:%S')] step $STEP $name -> $log"
    local t0=$SECONDS
    "$@" > "$log" 2>&1 || { echo "step $STEP $name failed: see $WORK/$log" >&2; tail -20 "$log" >&2; exit 1; }
    echo "    done in $((SECONDS - t0)) s"
}

CHARARG=()
[ -n "$CHAR" ] && CHARARG=(--char "$CHAR")

step v3load_list "$PY" "$HERE/v3load.py" "${LOGS[@]}" --list
if [ "$DRY" = 0 ] && [ "$STEP" -le "$STOP" ]; then cp run_full_01_v3load_list.log v3load_list.txt; fi
step v3load "$PY" "$HERE/v3load.py" "${LOGS[@]}" "${CHARARG[@]}"
step synth "$PY" "$HERE/synth.py" "${LOGS[@]}" --dump "$DUMP" --out synth.pkl
audits() { for s in audit sensors sensors2 evidence; do "$PY" "$HERE/$s.py" || return 1; done; }
step audits audits

export HUGINN_FIT_SYNTH="$WORK/synth.pkl"
export HUGINN_FIT_BOUNDS=on
step cv_picks "$PY" "$HERE/cv.py" picks
step pairs "$PY" "$HERE/pairs.py"
step drift "$PY" "$HERE/drift.py"
step gradcheck "$PY" "$HERE/gradcheck.py"
step curve "$PY" "$HERE/curve.py"
HONEST_SPECS=('theta + b (doc 9)' 'theta + b + recent_<family>' 'theta + b + recent + A* feature'
              'theta + recent + A* feature (no b)')
honest_all() {   # one process per spec (cached), then one naming them all to combine
    local pids=() i=0
    for s in "${HONEST_SPECS[@]}"; do
        "$PY" "$HERE/honest.py" picks --spec "$s" > "honest_part_$i.log" 2>&1 & pids+=($!)
        i=$((i + 1))
    done
    for p in "${pids[@]}"; do wait "$p" || return 1; done
    "$PY" "$HERE/honest.py" picks --spec "${HONEST_SPECS[@]}"
}
step honest honest_all
EXPORTARG=(--curve "$WORK/curve_encumbrance.json" --forms "$DUMP" --out bootstrap.json)
[ -n "$SPEC" ] && EXPORTARG+=(--spec "$SPEC")
step export "$PY" "$HERE/export.py" "${EXPORTARG[@]}"
[ "$DRY" = 1 ] || [ "$STEP" -gt "$STOP" ] || echo "wrote $WORK/bootstrap.json (a scratch bootstrap: not configs/)"
