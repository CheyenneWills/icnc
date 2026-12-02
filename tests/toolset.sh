# Choose the Icon tools a test script compares against (source it):
#    . ./toolset.sh icon      Arizona Icon 9.5
#    . ./toolset.sh unicon    Unicon
#
# Configure with ICON_HOME and UNICON_HOME: each is a source tree (built)
# or an installation prefix with bin/icont and bin/iconx (and bin/unicon).
# The test suites are found in ICON_TESTS and UNICON_TESTS, by default
# $ICON_HOME/tests/general and $UNICON_HOME/tests/general.  Unset, the tools
# on PATH are used.  The choice is reported on the first line of output.
case "$1" in
   icon) TS_HOME=$ICON_HOME ;;
   unicon) TS_HOME=$UNICON_HOME ;;
   *) echo "toolset.sh: icon or unicon" >&2; exit 2 ;;
esac
if [ -n "$TS_HOME" ]; then
   [ -x "$TS_HOME/bin/icont" ] && [ -x "$TS_HOME/bin/iconx" ] ||
      { echo "toolset: no bin/icont and bin/iconx in $TS_HOME" >&2; exit 2; }
   PATH="$TS_HOME/bin:$PATH"
   export PATH
fi
ICNC_ICONT=$(command -v icont) || { echo "toolset: no icont on PATH (set ICON_HOME or UNICON_HOME)" >&2; exit 2; }
export ICNC_ICONT
if [ "$1" = unicon ]; then
   ICNC_UNICON=$(command -v unicon) || { echo "toolset: no unicon (set UNICON_HOME)" >&2; exit 2; }
   export ICNC_UNICON
   # programs that load C functions find the IPL's libcfunc.so (Unicon's
   # iconx puts its own directory on FPATH)
   FPATH="$(dirname "$ICNC_ICONT")${FPATH:+ $FPATH}"
   export FPATH
fi
echo "[$1 tools: $(dirname "$ICNC_ICONT")]"
