#!/bin/bash
# Trial build only: a file that doesn't compile is reported and skipped, so one run lists everything an iPhone build still misses.
o=""; p=""; for a in "$@"; do [ "$p" = "-o" ] && o="$a"; p="$a"; done
"$@"; rc=$?
if [ $rc -ne 0 ]; then echo "GBFAIL $o" >&2; [ -n "$o" ] && : > "$o"; fi
exit 0
