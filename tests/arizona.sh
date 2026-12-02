#!/bin/bash
# Run the Arizona Icon 9.5 test suite ($ICON_TESTS, by default
# $ICON_HOME/tests/general) through icnc, with that Icon's icont as the
# front end and its IPL ($ICON_IPL, by default $ICON_HOME/ipl), and compare
# stdout+stderr with the .std files, as its Test-icon script does.
# usage: tests/arizona.sh [name ...]
HERE=$(cd "$(dirname "$0")" && pwd)
ICNC=${ICNC:-$HERE/../bin/icnc}
export ICNC_HOME=${ICNC_HOME:-$(cd "$HERE/.." && pwd)}
. "$HERE"/toolset.sh icon    # the reference Icon or Unicon
G=${ICON_TESTS:-${ICON_HOME:+$ICON_HOME/tests/general}}
[ -n "$G" ] && [ -d "$G" ] || { echo "SKIP arizona (set ICON_TESTS or ICON_HOME to an Icon source tree)"; exit 0; }
OUT=${TMPDIR:-/tmp}/icnc-az.$$
mkdir -p "$OUT"
cd "$G"
# link the Arizona Icon program library (the suite was written against it)
IPL=${ICON_IPL:-${ICON_HOME:+$ICON_HOME/ipl}}
if [ -d "$IPL/procs" ]; then
   export IPATH="$IPL/procs" LPATH="$IPL/incl"
   # the IPL's C functions (for loadfunc): build libcfunc.so and cfunc.icn as
   # the IPL's cfuncs Makefile does; iconx puts their directory on FPATH
   if [ -d "$IPL/cfuncs" ]; then
      CF=$OUT/libcfunc.d
      mkdir -p "$CF"
      ( cd "$IPL/cfuncs" &&
        for c in bitcount external files fpoll internal lgconv osf pack ppm process tconnect; do
           ${CC:-cc} -O -fPIC -c -o "$CF/$c.o" "$c.c" || exit 1; done &&
        cd "$CF" && ${CC:-cc} -shared -fPIC -o libcfunc.so *.o &&
        (cd "$IPL/cfuncs" && sh mkfunc.sh libcfunc.so $(cd "$CF" && ls *.o)) > cfunc.icn
      ) >/dev/null 2>&1 && export IPATH="$CF $IPATH" FPATH="$CF"
   fi
else
   unset IPATH
fi
pass=0; fail=0; failed=""
[ $# -eq 0 ] && set -- $(ls *.std | sed 's/\.std$//')
for b in "$@"; do
   in=/dev/null; [ -f "$b.dat" ] && in="$b.dat"
   if ! "$ICNC" -o "$OUT/$b" "$b.icn" 2> "$OUT/$b.cerr"; then
      echo "FAIL $b (compile): $(grep -v '^$' "$OUT/$b.cerr" | head -1)"
      fail=$((fail+1)); failed="$failed $b"; continue
   fi
   (cd "$G" && timeout 30 bash -c 'exec -a "./$0" "$1"' "$b" "$OUT/$b" < "$in" > "$OUT/$b.out" 2>&1)
   if cmp -s "$b.std" "$OUT/$b.out"; then
      pass=$((pass+1))
   else
      echo "FAIL $b: $(diff "$b.std" "$OUT/$b.out" | grep -c '^[<>]') diff lines"
      fail=$((fail+1)); failed="$failed $b"
   fi
done
echo "passed $pass, failed $fail:$failed"
[ -n "$KEEP" ] && echo "outputs in $OUT" || rm -rf "$OUT"
