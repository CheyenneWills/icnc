#!/bin/sh
# Compare icnc-compiled programs against the reference icont/iconx.
# usage: tests/run.sh [test.icn ...]
cd "$(dirname "$0")"
ICNC=${ICNC:-$(pwd)/../bin/icnc}
export ICNC_HOME=${ICNC_HOME:-$(cd .. && pwd)}
. "$(pwd)"/toolset.sh unicon    # the reference Icon or Unicon
OUT=${TMPDIR:-/tmp}/icnc-tests.$$
mkdir -p "$OUT"
pass=0; fail=0; failed=""
[ $# -eq 0 ] && set -- *.icn
for t in "$@"; do
   b=${t%.icn}
   in=/dev/null; [ -f "$b.in" ] && in="$b.in"
   # a test whose first line is "# -U" uses Unicon syntax; "# -icon": Icon
   # 9.5 semantics, against the configured Arizona Icon (ICON_HOME)
   uflag=; dflag=-unicon; iconenv=
   if head -1 "$t" | grep -q '^# -icon'; then
      [ -n "$ICON_HOME" ] && [ -x "$ICON_HOME/bin/icont" ] || { echo "SKIP $b (no ICON_HOME)"; continue; }
      dflag=; iconenv="ICNC_ICONT=$ICON_HOME/bin/icont"
      (cd "$OUT" && PATH="$ICON_HOME/bin:$PATH" icont -s -o "$b.ref" "$OLDPWD/$t") >/dev/null 2>&1 || { echo "SKIP $b (Icon's icont failed)"; continue; }
   elif [ -f "$b.std" ]; then
      # expected output kept with the test (where the reference cannot
      # give it: nondeterministic thread scheduling, for example)
      uflag=; head -1 "$t" | grep -q '^# -U' && uflag=-U
      cp "$b.std" "$OUT/$b.expect"; es=0
   elif head -1 "$t" | grep -q '^# -U'; then
      uflag=-U
      (cd "$OUT" && cp "$OLDPWD/$t" . && unicon -s -o "$b.ref" "$t") >/dev/null 2>&1 || { echo "SKIP $b (unicon failed)"; continue; }
   else
      icont -s -o "$OUT/$b.ref" "$t" >/dev/null 2>&1 || { echo "SKIP $b (icont failed)"; continue; }
   fi
   [ -f "$b.std" ] || { timeout 10 "$OUT/$b.ref" < "$in" > "$OUT/$b.expect" 2>/dev/null; es=$?; }
   if ! env $iconenv "$ICNC" $uflag $dflag -o "$OUT/$b.bin" "$t" 2> "$OUT/$b.cerr"; then
      echo "FAIL $b (compile)"; sed 's/^/    /' "$OUT/$b.cerr" | head -5
      fail=$((fail+1)); failed="$failed $b"; continue
   fi
   timeout 10 "$OUT/$b.bin" < "$in" > "$OUT/$b.got" 2>"$OUT/$b.err"; gs=$?
   if cmp -s "$OUT/$b.expect" "$OUT/$b.got" && [ $es -eq $gs ]; then
      pass=$((pass+1))
   else
      echo "FAIL $b (status ref=$es got=$gs)"
      diff "$OUT/$b.expect" "$OUT/$b.got" | head -10 | sed 's/^/    /'
      head -5 "$OUT/$b.err" | sed 's/^/    /'
      fail=$((fail+1)); failed="$failed $b"
   fi
done
echo "passed $pass, failed $fail$failed"
rm -rf "$OUT"
[ $fail -eq 0 ]
