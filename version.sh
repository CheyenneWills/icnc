#!/bin/sh
# version.sh -- print icnc's version: from git in a checkout of icnc
# (git describe: v0.01, v0.01-3-gabc1234, ...-dirty), otherwise from the
# VERSION file, which git archive fills in (export-subst), otherwise
# "unknown"
cd "$(dirname "$0")" || exit 1
if [ "$(git rev-parse --show-toplevel 2>/dev/null)" = "$(pwd -P)" ] &&
   v=$(git describe --tags --dirty --always 2>/dev/null) && [ -n "$v" ]; then
    echo "$v"
    exit 0
fi
v=$(cat VERSION 2>/dev/null)
case "$v" in
    '' | *'$Format'*) echo unknown ;;
    *) echo "$v" ;;
esac
