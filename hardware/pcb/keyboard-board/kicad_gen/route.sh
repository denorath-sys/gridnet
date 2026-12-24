#!/usr/bin/env bash
#
# Make the board from the scripts: symbols, schematic, placement, tracks, ground, checks.
#
#     FREEROUTING_JAR=/path/to/freerouting.jar JAVA=/path/to/java ./route.sh
#
# Freerouting says "completed" also when connections are missing, so DRC decides.
#
set -euo pipefail
cd "$(dirname "$0")"

JAVA="${JAVA:-java}"
FREEROUTING_JAR="${FREEROUTING_JAR:?set FREEROUTING_JAR to the freerouting jar}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
BOARD=../keyboard-board.kicad_pcb
SCHEMATIC=../keyboard-board.kicad_sch

python3 layout.py
python3 build_library.py
python3 build_schematic.py
kicad-cli sch erc "$SCHEMATIC" --severity-error --exit-code-violations -o "$WORK/erc.txt" || { cat "$WORK/erc.txt"; exit 1; }
kicad-cli sch export netlist "$SCHEMATIC" --format kicadsexpr -o /tmp/keyboard-board.net

for attempt in 1 2 3; do
    echo "== attempt $attempt =="
    python3 build_pcb.py
    python3 build_pcb.py --dsn "$WORK/board.dsn"
    "$JAVA" -jar "$FREEROUTING_JAR" -de "$WORK/board.dsn" -do "$WORK/board.ses" --gui.enabled=false -mp "${PASSES:-20}" 2>&1 |
        grep -E "session completed" || true
    python3 -c "
import pcbnew
board = pcbnew.LoadBoard('$BOARD')
pcbnew.ImportSpecctraSES(board, '$WORK/board.ses')
board.Save('$BOARD')"
    python3 build_pcb.py --pour
    if kicad-cli pcb drc "$BOARD" --severity-all --schematic-parity --exit-code-violations -o "$WORK/drc.txt"; then
        python3 check.py
        exit 0
    fi
    grep -A3 "^\[" "$WORK/drc.txt" | sed -n 1,60p
done
echo "gave up" >&2
exit 1
