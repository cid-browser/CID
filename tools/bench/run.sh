#!/bin/sh
# CID vs Brave on Linux: load time, memory and CPU, with nothing on the screen and no
# sound (see README.md). Runs both benchmarks, one after the other:
#   seq    eight sites opened one after another, like someone browsing
#   first  a restored session: eight tabs at start, until the visible one has loaded
#
# Usage: tools/bench/run.sh [seq|first|all]   (default: seq and first)
# Environment: ROUNDS (default 3), RUNS, URLS, CID_EXE, BRAVE_EXE… as in bench.js.
# Results: tools/bench/.work/log.txt and results-<mode>.json.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)

# From inside a Flatpak (VS Code's sandbox) the browsers, KWin and /proc are the host's.
if [ -f /.flatpak-info ]; then
    exec flatpak-spawn --host --env=ROUNDS="${ROUNDS:-3}" ${RUNS:+--env=RUNS="$RUNS"} \
        ${URLS:+--env=URLS="$URLS"} ${CID_EXE:+--env=CID_EXE="$CID_EXE"} \
        ${BRAVE_EXE:+--env=BRAVE_EXE="$BRAVE_EXE"} "$HERE/run.sh" "$@"
fi

for tool in kwin_wayland Xwayland dbus-daemon; do
    command -v "$tool" >/dev/null || { echo "$tool is needed" >&2; exit 1; }
done
NODE="$HERE/.work/node/bin/node"
[ -x "$NODE" ] || NODE=$(command -v node) || { echo "Node.js 22 or later is needed" >&2; exit 1; }

case "${1:-both}" in
    both) MODES="seq first" ;;
    seq|first|all) MODES=$1 ;;
    *) echo "usage: $0 [seq|first|all]" >&2; exit 2 ;;
esac

export ROUNDS="${ROUNDS:-3}"
LOG="$HERE/.work/log.txt"
START=$( [ -f "$LOG" ] && wc -l < "$LOG" || echo 0 )
for mode in $MODES; do
    # Lower priority: the desktop stays usable, and both browsers get the same treatment.
    MODE=$mode nice -n 5 "$NODE" "$HERE/bench.js"
    cp "$HERE/.work/results.json" "$HERE/.work/results-$mode.json"
done
echo
tail -n +"$((START + 1))" "$LOG" | grep '^===\|^AVG\|^ERROR' || true
