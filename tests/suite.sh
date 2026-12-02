#!/bin/sh
# Run the Icon programs from Unicon's tests/general suite ($UNICON_TESTS, by
# default $UNICON_HOME/tests/general) through icnc and compare stdout with
# that Unicon's icont/iconx (or the suite's stand/*.std).
# usage: tests/suite.sh [name ...]
HERE=$(cd "$(dirname "$0")" && pwd)
ICNC=${ICNC:-$HERE/../bin/icnc}
export ICNC_HOME=${ICNC_HOME:-$(cd "$HERE/.." && pwd)}
. "$HERE"/toolset.sh unicon    # the reference Icon or Unicon
G=${UNICON_TESTS:-${UNICON_HOME:+$UNICON_HOME/tests/general}}
[ -n "$G" ] && [ -d "$G" ] || { echo "SKIP suite (set UNICON_TESTS or UNICON_HOME to a Unicon source tree)"; exit 0; }
OUT=${TMPDIR:-/tmp}/icnc-suite.$$
mkdir -p "$OUT"
cd "$G"
pass=0; fail=0; failed=""
[ $# -eq 0 ] && set -- $(ls *.icn | sed 's/\.icn$//')
for b in "$@"; do
   in=/dev/null; [ -f "data/$b.dat" ] && in="data/$b.dat"
   icont -s -o "$OUT/$b.ref" "$b.icn" >/dev/null 2>&1 || { echo "SKIP $b (icont)"; continue; }
   (cd "$G" && timeout 20 "$OUT/$b.ref" < "$in" > "$OUT/$b.expect" 2>/dev/null); es=$?
   if ! "$ICNC" -unicon -o "$OUT/$b.bin" "$b.icn" 2> "$OUT/$b.cerr"; then
      echo "FAIL $b (compile): $(head -1 "$OUT/$b.cerr")"
      fail=$((fail+1)); failed="$failed $b"; continue
   fi
   (cd "$G" && timeout 20 "$OUT/$b.bin" < "$in" > "$OUT/$b.got" 2>"$OUT/$b.err"); gs=$?
   # the reference is the installed iconx; Unicon's own expected output
   # (stand/*.std) is also accepted, where the installed build disagrees
   # with it (e.g. overflow: Unicon 13.2's binary yields inf, the suite 204)
   if { cmp -s "$OUT/$b.expect" "$OUT/$b.got" && [ $es -eq $gs ]; } ||
      { [ -f "stand/$b.std" ] && cmp -s "stand/$b.std" "$OUT/$b.got"; }; then
      pass=$((pass+1))
   else
      echo "FAIL $b (status ref=$es got=$gs) $(diff "$OUT/$b.expect" "$OUT/$b.got" | grep -c '^[<>]') diff lines; $(grep -m1 -i 'error' "$OUT/$b.err")"
      fail=$((fail+1)); failed="$failed $b"
   fi
done
echo "passed $pass, failed $fail:$failed"
[ -n "$KEEP" ] && echo "outputs in $OUT" || rm -rf "$OUT"
