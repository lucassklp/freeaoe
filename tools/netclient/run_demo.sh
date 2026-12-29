#!/usr/bin/env bash
# A 1x1 network match between the two example bots, with three windows:
#
#   player 1  the C# bot (BasicControls), its window shows exactly what player 1 sees
#   player 2  the Python bot (basic_controls.py), the same for player 2
#   spectator the server's window: F1/F2 one player's view, F11 everything
#
# The player windows are freeaoe clients in observer mode (--watch): they get
# the same data as the bot playing that slot, and can't give orders. This
# terminal shows the server's match log as it is written.
#
# Usage: tools/netclient/run_demo.sh [--port=27015] [--game-sample=arabia|duel] [--map-seed=N]
# Ctrl+C here, or closing the spectator window, stops everything.

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BUILD="${FREEAOE_BUILD:-$ROOT/build}"
FREEAOE="$BUILD/freeaoe"

PORT=27015
SAMPLE=arabia
SEED=""
for arg in "$@"; do
    case "$arg" in
        --port=*) PORT="${arg#*=}" ;;
        --game-sample=*) SAMPLE="${arg#*=}" ;;
        --map-seed=*) SEED="${arg#*=}" ;;
        -h|--help) sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown option $arg (see --help)" >&2; exit 2 ;;
    esac
done

if [[ ! -x "$FREEAOE" ]]; then
    echo "freeaoe not built: $FREEAOE (build it, or set FREEAOE_BUILD to the build folder)" >&2
    exit 1
fi
command -v dotnet > /dev/null || { echo "dotnet not found (the C# bot needs the .NET 10 SDK)" >&2; exit 1; }
command -v python3 > /dev/null || { echo "python3 not found" >&2; exit 1; }

RUN_DIR="$ROOT/logs/demo-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$RUN_DIR"

echo "Building the C# bot..."
DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 dotnet build "$HERE/csharp/BasicControls" -v quiet -nologo > "$RUN_DIR/dotnet-build.txt" 2>&1 \
    || { cat "$RUN_DIR/dotnet-build.txt"; exit 1; }
CSHARP_BOT="$HERE/csharp/BasicControls/bin/Debug/net10.0/BasicControls.dll"

# Where the windows go (two monitors: players on the bigger one, spectator on the other)
eval "$(python3 "$HERE/demo_layout.py")"

PIDS=()
SERVER_PID=""
cleanup() {
    trap - EXIT INT TERM
    echo
    echo "Stopping..."
    for pid in "${PIDS[@]}"; do
        kill "$pid" 2> /dev/null || true
    done
    [[ -n "$SERVER_PID" ]] && kill "$SERVER_PID" 2> /dev/null || true
    wait 2> /dev/null || true
    echo "Outputs of every program: $RUN_DIR"
}
trap cleanup EXIT INT TERM

# The server makes the map and waits for two players; its window is the spectator
SERVER_ARGS=(--server --port="$PORT" --team-size=1 --game-sample="$SAMPLE" --allow-observers
             --log-dir="$ROOT/logs" --window-pos="$SPEC_POS" --window-scale="$SPEC_SCALE")
[[ -n "$SEED" ]] && SERVER_ARGS+=(--map-seed="$SEED")
echo "Starting the server on UDP port $PORT ($SAMPLE)..."
"$FREEAOE" "${SERVER_ARGS[@]}" > "$RUN_DIR/server.txt" 2>&1 &
SERVER_PID=$!

LOG=""
for _ in $(seq 1 600); do
    if ! kill -0 "$SERVER_PID" 2> /dev/null; then
        echo "The server stopped:" >&2
        tail -20 "$RUN_DIR/server.txt" >&2
        exit 1
    fi
    LOG="$(sed -n 's/^Server listening on .*, log: //p' "$RUN_DIR/server.txt" | head -1)"
    [[ -n "$LOG" ]] && break
    sleep 0.1
done
if [[ -z "$LOG" ]]; then
    echo "The server did not open (see $RUN_DIR/server.txt)" >&2
    exit 1
fi
[[ "$LOG" = /* ]] || LOG="$PWD/$LOG"

# The windows of the two players: observers, they see what that player sees
"$FREEAOE" --connect="127.0.0.1:$PORT" --watch=1 --player-name="Window P1" \
    --window-pos="$P1_POS" --window-scale="$P_SCALE" > "$RUN_DIR/window-player1.txt" 2>&1 &
PIDS+=($!)
"$FREEAOE" --connect="127.0.0.1:$PORT" --watch=2 --player-name="Window P2" \
    --window-pos="$P2_POS" --window-scale="$P_SCALE" > "$RUN_DIR/window-player2.txt" 2>&1 &
PIDS+=($!)

# The players: C# in team 1 (player 1), Python in team 2 (player 2). --stay keeps
# them in the match after their steps, leaving would count as resigning.
dotnet "$CSHARP_BOT" --port "$PORT" --name CSharp --team 1 --stay > "$RUN_DIR/player1-csharp.txt" 2>&1 &
PIDS+=($!)
python3 -u "$HERE/python/basic_controls.py" --port "$PORT" --name Python --team 2 --stay > "$RUN_DIR/player2-python.txt" 2>&1 &
PIDS+=($!)

echo
echo "Player 1 (C#):     $RUN_DIR/player1-csharp.txt"
echo "Player 2 (Python): $RUN_DIR/player2-python.txt"
echo "Server log:        $LOG"
echo "Spectator keys: F1 player 1's view, F2 player 2's view, F11 everything. Ctrl+C here stops it all."
echo
python3 "$HERE/show_log.py" --follow --pid "$SERVER_PID" "$LOG"
