#!/bin/sh
# Unicon's messaging files against local servers (msgservers.py: HTTP,
# HTTPS with a self-signed certificate, SMTP and POP).
# usage: tests/messaging.sh
cd "$(dirname "$0")/messaging"
HERE=$(pwd)
ICNC=${ICNC:-$HERE/../../bin/icnc}
export ICNC_HOME=${ICNC_HOME:-$(cd ../.. && pwd)}
. "$(pwd)/.."/toolset.sh unicon    # the reference Icon or Unicon
W=$(mktemp -d)
trap 'kill $SRV 2>/dev/null; wait $SRV 2>/dev/null; [ -n "$KEEP" ] && cat "$W/srv.log"; rm -rf "$W"' EXIT
mkdir -p "$W/www" && printf 'line one\nline two\n' > "$W/www/hello.txt"
cp msgservers.py "$W/"
(cd "$W" && openssl req -x509 -newkey rsa:2048 -nodes -keyout key.pem -out cert.pem \
   -days 2 -subj /CN=localhost >/dev/null 2>&1) || { echo "SKIP messaging (openssl)"; exit 0; }
python3 "$W/msgservers.py" > "$W/srv.log" 2>&1 &
SRV=$!
sleep 1
"$ICNC" -U -unicon -o "$W/messaging" messaging.icn || { echo "FAIL messaging (compile)"; exit 1; }
(cd "$W" && UNICON_SMTPSERVER=127.0.0.1:18025 UNICON_USERADDRESS=me@here timeout 20 ./messaging) > "$W/got" 2>&1
sleep 0.2
cat "$W/mail.out" "$W/pop.out" >> "$W/got" 2>/dev/null
[ -n "$SAVE" ] && cp "$W/got" messaging.std
pass=0 fail=
if cmp -s messaging.std "$W/got"; then pass=1
else fail=messaging; echo "FAIL messaging"; diff messaging.std "$W/got" | head -20; fi
# messaging in threads (the servers' mail and POP state as left above)
"$ICNC" -U -unicon -o "$W/threadmsg" threadmsg.icn || { echo "FAIL threadmsg (compile)"; exit 1; }
(cd "$W" && UNICON_SMTPSERVER=127.0.0.1:18025 UNICON_USERADDRESS=me@here timeout 20 ./threadmsg) > "$W/tgot" 2>&1
[ -n "$SAVE" ] && cp "$W/tgot" threadmsg.std
if cmp -s threadmsg.std "$W/tgot"; then pass=$((pass + 1))
else fail="$fail threadmsg"; echo "FAIL threadmsg"; diff threadmsg.std "$W/tgot" | head -20; fi
if [ -z "$fail" ]; then echo "passed $pass, failed 0"; else echo "passed $pass, failed:$fail"; exit 1; fi
