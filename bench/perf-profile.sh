#!/bin/sh
# Profile icnc-compiled benchmark programs with perf, for the performance
# pass: hardware counters, the hottest symbols, and annotated code of the
# hottest ones, for the current build (NAME.icnc) and, when present, the
# C-runtime baseline (NAME.base, from ICNC_BASE=... bench/run.py).
#
# usage: bench/perf-profile.sh [benchmark ...]      (default: a mixed set)
#
# Needs perf, the programs built by bench/run.py (bench/work), and
# permission to use the counters: run as root, or first
#    sudo sysctl kernel.perf_event_paranoid=1
# Writes bench/perf-report.txt.gz -- send that file back.
set -u
cd "$(dirname "$0")/work" || { echo "run bench/run.py first"; exit 1; }
OUT=$(cd .. && pwd)/perf-report.txt
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

# name, then its arguments (as bench/run.py runs them); ipxref reads stdin
args_of() {
   case $1 in
      concord) echo "concord.data" ;;
      ipxref) echo "" ;;
      queens) echo "12" ;;
      binary-trees) echo "14" ;;
      fannkuch) echo "9" ;;
      fasta) echo "250000" ;;
      k-nucleotide) echo "knuc.dat" ;;
      mandelbrot) echo "750" ;;
      meteor-contest) echo "600" ;;
      n-body) echo "100000" ;;
      pidigits) echo "7000" ;;
      reverse-complement) echo "revcomp.dat" ;;
      spectral-norm) echo "300" ;;
      rsg) echo "rsg.data" ;;
      deal) echo "50000" ;;
   esac
}

[ $# -eq 0 ] && set -- mandelbrot ipxref reverse-complement queens concord k-nucleotide binary-trees spectral-norm

EVENTS=cycles,instructions,branches,branch-misses,cache-references,cache-misses,L1-dcache-load-misses,L1-icache-load-misses,dTLB-load-misses
{
   echo "perf profile of icnc benchmarks, $(date)"
   echo "host: $(uname -srm); $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2)"
   echo "perf: $(perf --version)"
   echo "icnc: $(git -C .. log --format='%h %s' -1 2>/dev/null)"
} > "$OUT"

for b in "$@"; do
   a=$(args_of "$b")
   in=/dev/null
   [ "$b" = ipxref ] && in=ipxref.big
   for impl in icnc base; do
      exe=./$b.$impl
      [ -x "$exe" ] || continue
      {
         echo
         echo "=================================================================="
         echo "== $b ($impl) $a"
         echo "=================================================================="
         echo "-- perf stat (3 runs)"
      } >> "$OUT"
      perf stat -r 3 -e "$EVENTS" -- $exe $a < $in > /dev/null 2>> "$OUT"
      perf record -q -F 4999 -g -o "$TMP/$b.$impl.data" -- $exe $a < $in > /dev/null 2>&1
      {
         echo "-- hottest symbols (self time)"
         perf report -i "$TMP/$b.$impl.data" --stdio --no-children --sort symbol \
            --percent-limit 0.5 -g none 2>/dev/null | grep -v '^#' | grep -v '^$' | head -40
         echo "-- callers of the hottest runtime functions"
         perf report -i "$TMP/$b.$impl.data" --stdio --no-children --sort symbol \
            --percent-limit 3 -g caller,0.5,callee,function,percent --max-stack 6 2>/dev/null |
            grep -v '^#' | grep -v '^$' | head -120
      } >> "$OUT"
      if [ "$impl" = icnc ]; then
         # annotated code of the three hottest symbols
         for sym in $(perf report -i "$TMP/$b.$impl.data" --stdio --no-children --sort symbol \
                        -g none 2>/dev/null | grep -v '^#' | grep '%' | head -3 |
                        sed 's/.*\] //; s/ *$//'); do
            {
               echo "-- annotate $sym"
               perf annotate -i "$TMP/$b.$impl.data" --stdio -s "$sym" 2>/dev/null |
                  grep -v '^\s*0\.00 *:' | awk '$1+0 >= 0.3 || /^ *Percent/ || /^ *:/' | head -80
            } >> "$OUT"
         done
      fi
   done
done
gzip -f "$OUT"
echo "wrote $OUT.gz"
