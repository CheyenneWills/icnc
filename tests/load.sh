#!/bin/sh
# load() and execution monitoring: programs compiled with icnc -shared,
# loaded and monitored by others, against the configured Unicon running
# the same programs.
# usage: tests/load.sh
cd "$(dirname "$0")/load"
ICNC=${ICNC:-$(pwd)/../../bin/icnc}
export ICNC_HOME=${ICNC_HOME:-$(cd ../.. && pwd)}
. "$(pwd)/.."/toolset.sh unicon    # the reference Icon or Unicon
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
pass=0; fail=0; failed=""
for c in child child2; do
   "$ICNC" -U -unicon -shared -o "$W/$c.so" $c.icn || { echo "FAIL $c (compile)"; exit 1; }
done
# the reference: the same programs under the configured Unicon (the stored
# .std files if it cannot build them)
mkdir -p "$W/ref" && cp child.icn child2.icn mon.icn mon2.icn "$W/ref/"
(cd "$W/ref" && for p in child child2 mon mon2; do unicon -s $p.icn > /dev/null 2>&1 || exit 1; done) && live=1 || live=
for m in mon mon2; do
   if [ -n "$live" ]; then (cd "$W/ref" && timeout 20 ./$m) > "$W/$m.expect" 2>&1
   else cp $m.std "$W/$m.expect"; fi
   "$ICNC" -U -unicon -o "$W/$m" $m.icn || { echo "FAIL $m (compile)"; fail=$((fail+1)); continue; }
   (cd "$W" && timeout 20 ./$m) > "$W/$m.got" 2>&1
   if cmp -s "$W/$m.expect" "$W/$m.got"; then pass=$((pass+1))
   else echo "FAIL $m"; diff "$W/$m.expect" "$W/$m.got" | head -10; fail=$((fail+1)); failed="$failed $m"; fi
done
echo "passed $pass, failed $fail$failed"
