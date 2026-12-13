#!/bin/bash

echo "=== LGN Execution Auto-Restart Wrapper ==="
RESTART_COUNT=0
MAX_RESTARTS=15
MAX_RUNTIME_HOURS=72
SYMBOL="XLMUSDC"

INITIAL_START_TIME=$(date +%s)
echo "[WRAPPER] Initial start time: $(date -d @$INITIAL_START_TIME)"
echo "[WRAPPER] Maximum runtime: $MAX_RUNTIME_HOURS hours"
echo "[WRAPPER] Target symbol: $SYMBOL"

while [ $RESTART_COUNT -le $MAX_RESTARTS ]; do
    CURRENT_TIME=$(date +%s)
    ELAPSED_HOURS=$(( (CURRENT_TIME - INITIAL_START_TIME) / 3600 ))

    if [ $ELAPSED_HOURS -ge $MAX_RUNTIME_HOURS ]; then
        echo "[WRAPPER] Maximum runtime of $MAX_RUNTIME_HOURS hours reached. Stopping."
        break
    fi

    echo "[WRAPPER] Restart count: $RESTART_COUNT/$MAX_RESTARTS"
    echo "[WRAPPER] Elapsed time: $ELAPSED_HOURS hours (max: $MAX_RUNTIME_HOURS hours)"

    echo "[WRAPPER] Starting main trading program..."
    ./BinanceTradingSystem
    EXIT_CODE=$?
    echo "[WRAPPER] Main program exited with code: $EXIT_CODE"

    echo "[DEBUG] Raw exit code: $EXIT_CODE"
    if [ $EXIT_CODE -eq 0 ]; then
        echo "  -> Normal exit (0)"
    elif [ $EXIT_CODE -eq 100 ]; then
        echo "  -> Error restart (100)"
    elif [ $EXIT_CODE -eq 139 ]; then
        echo "  -> Segmentation fault (139)"
    else
        echo "  -> Other error ($EXIT_CODE)"
    fi

    if [ $EXIT_CODE -eq 100 ] || [ $EXIT_CODE -eq 139 ]; then
        RESTART_COUNT=$((RESTART_COUNT + 1))
        echo "[WRAPPER] Critical error detected (restart $RESTART_COUNT/$MAX_RESTARTS)"

        if [ $RESTART_COUNT -ge $MAX_RESTARTS ]; then
            echo "[WRAPPER] MAX_RESTARTS reached! Stopping."
            break
        fi

        echo "[WRAPPER] Waiting 10 seconds..."
        sleep 10
        echo "[WRAPPER] Restarting..."
        echo "========================================="
    else
        echo "[WRAPPER] Normal exit (code: $EXIT_CODE), not restarting"
        break
    fi
done

echo "[WRAPPER] Final exit after $RESTART_COUNT restarts"
echo "[WRAPPER] Last restart time: $(date)"