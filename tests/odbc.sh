#!/bin/sh
# SQL databases through ODBC (open(dsn, "o"), sql, fetch, the catalog
# functions), against odbc/minidrv.c, a test driver over SQLite, through
# the unixODBC driver manager.
# usage: tests/odbc.sh
cd "$(dirname "$0")/odbc"
ICNC=${ICNC:-$(pwd)/../../bin/icnc}
export ICNC_HOME=${ICNC_HOME:-$(cd ../.. && pwd)}
. "$(pwd)/.."/toolset.sh unicon    # the reference Icon or Unicon
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
${CC:-cc} -shared -fPIC -O1 -o "$W/minidrv.so" minidrv.c -lsqlite3 -lodbcinst 2>"$W/cc.err" ||
   { echo "SKIP odbc (cannot build the test driver)"; exit 0; }
printf '[minidrv]\nDriver = %s/minidrv.so\n' "$W" > "$W/odbcinst.ini"
printf '[testdb]\nDriver = minidrv\nDatabase = %s/test.db\n' "$W" > "$W/odbc.ini"
"$ICNC" -U -unicon -o "$W/sql" sql.icn || { echo "FAIL odbc (compile)"; exit 1; }
ODBCSYSINI="$W" ODBCINI="$W/odbc.ini" timeout 20 "$W/sql" > "$W/got" 2>&1
[ -n "$SAVE" ] && cp "$W/got" sql.std
if cmp -s sql.std "$W/got"; then echo "passed 1, failed 0"
else echo "FAIL odbc"; diff sql.std "$W/got" | head -20; exit 1; fi
