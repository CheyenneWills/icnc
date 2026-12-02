#!/bin/sh
# run $1, wait for "ready", then type and click into its window
"$1" > "$2" 2>&1 &
P=$!
for i in $(seq 1 50); do grep -q ready "$2" 2>/dev/null && break; sleep 0.1; done
W=$(xdotool search --name evtest | head -1)
xdotool mousemove --window "$W" 20 30 click 1
xdotool key --window "$W" a shift+B Up
xdotool mousemove --window "$W" 50 60 mousedown 3 mousemove --window "$W" 70 80 mouseup 3
xdotool type --window "$W" "hi"
xdotool key --window "$W" Return
sleep 0.5
kill $P 2>/dev/null
wait $P 2>/dev/null
