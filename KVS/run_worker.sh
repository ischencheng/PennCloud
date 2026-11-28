#!/bin/bash
# Usage: ./run_worker.sh <PORT> <COORD_IP:PORT> <STORAGE_DIR> [--verbose]

if [ "$#" -lt 3 ]; then
  echo "Usage: $0 <PORT> <COORD> <STORAGE_DIR> [--verbose]"
  exit 1
fi

PORT=$1
COORD=$2
STORAGE=$3
VERBOSE_FLAG=""
if [ "$4" == "--verbose" ]; then
  VERBOSE_FLAG="-v"
fi

# Determine the directory where this script resides so we can reference the
# worker binary independent of the current working directory.
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

# set a unified log directory
LOG_DIR="$PROJECT_ROOT/logs"
mkdir -p "$LOG_DIR"

PIDFILE="$STORAGE/pid"
LOGFILE="$LOG_DIR/worker$PORT.log"

WORKER="${SCRIPT_DIR}/worker"

# assemble the command string (without redirection)
CMD="$WORKER -p $PORT -c $COORD $VERBOSE_FLAG $STORAGE"
echo "[INFO] Starting Worker: $CMD"

# start in the background, output to log
nohup $CMD > "$LOGFILE" 2>&1 &

NEWPID=$!
echo $NEWPID > "$PIDFILE"
echo "[INFO] Worker started with PID: $NEWPID (log: $LOGFILE)"
