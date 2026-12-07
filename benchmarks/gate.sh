#!/usr/bin/env bash
# Performance gate: counts the instructions every workload in
# benchmarks/gate takes on --interp, --vm and --jit (valgrind's
# cachegrind, which is exact and repeatable, unlike wall time), for the
# binary built from this tree and for one built from a base commit, and
# fails if this tree needs more than TOLERANCE (default 1%) more anywhere,
# or if the three backends disagree on a workload's output.
#
#   benchmarks/gate.sh              # this tree vs HEAD (uncommitted work)
#   benchmarks/gate.sh origin/main  # vs any ref
#   BASE_XS=path/to/xs benchmarks/gate.sh   # vs a binary you already have
#
# ./xs has to be built already. The base build goes to build/perf-base.
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
REF="${1:-HEAD}"
TOL="${TOLERANCE:-0.01}"
HEAD_XS="$ROOT/xs"

command -v valgrind >/dev/null || { echo "gate: needs valgrind" >&2; exit 2; }
[ -x "$HEAD_XS" ] || { echo "gate: build ./xs first" >&2; exit 2; }

if [ -n "${BASE_XS:-}" ]; then
    BASE="$BASE_XS"
else
    WT="$ROOT/build/perf-base"
    git worktree remove --force "$WT" >/dev/null 2>&1
    rm -rf "$WT"
    git worktree add --detach "$WT" "$REF" >/dev/null 2>&1 || { echo "gate: can't check out $REF" >&2; exit 2; }
    echo "gate: building $REF ($(git rev-parse --short "$REF"))"
    make -C "$WT" -j"$(nproc 2>/dev/null || echo 4)" >/dev/null 2>&1 || { echo "gate: $REF doesn't build" >&2; exit 2; }
    BASE="$WT/xs"
fi

count() {
    valgrind --tool=cachegrind --cache-sim=no --smc-check=all \
        --cachegrind-out-file=/dev/null "$@" 2>&1 >/dev/null |
        sed -n 's/.*I *refs: *//p' | tr -d ','
}

fail=0
report="| workload | backend | base | this tree | change |"$'\n'"|---|---|---:|---:|---:|"$'\n'
printf "%-10s %-7s %14s %14s %8s\n" workload backend base "this tree" change
for f in benchmarks/gate/${GATE_ONLY:-*}.xs; do
    name=$(basename "$f" .xs)
    ref_out=""
    for m in interp vm jit; do
        out=$("$HEAD_XS" --$m "$f" 2>&1)
        if [ -z "$ref_out" ]; then ref_out="$out"
        elif [ "$out" != "$ref_out" ]; then
            echo "gate: $name prints something else on --$m than on --interp" >&2
            fail=1
        fi
        b=$(count "$BASE" --$m "$f")
        h=$(count "$HEAD_XS" --$m "$f")
        if [ -z "$b" ] || [ -z "$h" ]; then
            echo "gate: couldn't count $name --$m" >&2; fail=1; continue
        fi
        pct=$(awk -v b="$b" -v h="$h" 'BEGIN { printf "%+.2f%%", (h - b) * 100.0 / b }')
        mark=""
        # a base that printed something else (an error, a bug since fixed)
        # did different work, so its count says nothing about speed
        if [ "$("$BASE" --$m "$f" 2>&1)" != "$out" ]; then
            mark="  (base output differs, not compared)"
        elif awk -v b="$b" -v h="$h" -v t="$TOL" 'BEGIN { exit !(h > b * (1 + t)) }'; then
            mark="  <- slower"; fail=1
        fi
        printf "%-10s %-7s %14s %14s %8s%s\n" "$name" "$m" "$b" "$h" "$pct" "$mark"
        report+="| $name | $m | $b | $h | $pct$mark |"$'\n'
    done
done

[ -n "${GITHUB_STEP_SUMMARY:-}" ] && printf "## Instruction counts\n\n%s" "$report" >> "$GITHUB_STEP_SUMMARY"
[ -z "${BASE_XS:-}" ] && git worktree remove --force "$ROOT/build/perf-base" >/dev/null 2>&1
if [ $fail -ne 0 ]; then
    echo "gate: FAILED (more than $(awk -v t="$TOL" 'BEGIN { print t * 100 }')% more instructions somewhere, or backends disagree)"
    exit 1
fi
echo "gate: ok"
