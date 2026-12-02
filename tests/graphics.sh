#!/bin/sh
# Icon's graphics under Xvfb: graphics/graphics.icn (drawing, attributes,
# images, text) and graphics/events.icn (keyboard and mouse input sent by
# xdotool), compared with the configured Unicon running the same programs.
# usage: tests/graphics.sh
cd "$(dirname "$0")/graphics"
ICNC=${ICNC:-$(pwd)/../../bin/icnc}
export ICNC_HOME=${ICNC_HOME:-$(cd ../.. && pwd)}
. "$(pwd)/.."/toolset.sh unicon    # the reference Icon or Unicon
command -v xvfb-run > /dev/null || { echo "SKIP graphics (no xvfb-run)"; exit 0; }
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
pass=0; fail=0; failed=""
# the reference: the same programs under the configured Unicon (the stored
# .std files if it cannot build them)
mkdir -p "$W/ref" && cp graphics.icn events.icn "$W/ref/"
(cd "$W/ref" && unicon -s graphics.icn > /dev/null 2>&1 && unicon -s events.icn > /dev/null 2>&1) && live=1 || live=
if [ -n "$live" ]; then (cd "$W/ref" && timeout 60 xvfb-run -a ./graphics) > "$W/graphics.expect" 2>&1
else cp graphics.std "$W/graphics.expect"; fi
"$ICNC" -U -unicon -o "$W/graphics" graphics.icn || { echo "FAIL graphics (compile)"; exit 1; }
(cd "$W" && timeout 60 xvfb-run -a ./graphics) > "$W/graphics.got" 2>&1
if cmp -s "$W/graphics.expect" "$W/graphics.got"; then pass=$((pass+1))
else echo "FAIL graphics"; diff "$W/graphics.expect" "$W/graphics.got" | head -10; fail=$((fail+1)); failed="$failed graphics"; fi
if command -v xdotool > /dev/null; then
   "$ICNC" -U -unicon -o "$W/events" events.icn || { echo "FAIL events (compile)"; exit 1; }
   if [ -n "$live" ]; then timeout 60 xvfb-run -a ./drive.sh "$W/ref/events" "$W/events.expect" > /dev/null 2>&1
   else cp events.std "$W/events.expect"; fi
   timeout 60 xvfb-run -a ./drive.sh "$W/events" "$W/events.got" > /dev/null 2>&1
   if cmp -s "$W/events.expect" "$W/events.got"; then pass=$((pass+1))
   else echo "FAIL events"; diff "$W/events.expect" "$W/events.got" | head -10; fail=$((fail+1)); failed="$failed events"; fi
else echo "SKIP events (no xdotool)"; fi
echo "passed $pass, failed $fail$failed"
