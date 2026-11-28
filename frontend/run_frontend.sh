#!/bin/bash
# Usage: ./run_frontend.sh <PORT> <COORD_IP:PORT> <STORAGE_DIR> [--verbose]

if [ "$#" -lt 2 ]; then
  echo "Usage: $0 <PORT> <COORD_IP:PORT> [LB_PORT]"
  exit 1
fi

PORT=$1
COORD=$2
LB_PORT=9100  # Default load balancer gRPC port

if [ "$#" -ge 3 ]; then
  if [ "$3" != "9100" ]; then
    echo "[WARNING] Specified load balancer port $3 is not 9100, but we force using 9100 as the gRPC port"
  fi
  LB_PORT=9100  # Force using 9100 as gRPC port, ignore user input
fi

# Get the absolute path of the script directory
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

# Set up storage directory
STORAGE="$SCRIPT_DIR/data/frontend$PORT"
mkdir -p "$STORAGE"

# Set up unified log directory
LOG_DIR="$PROJECT_ROOT/logs"
mkdir -p "$LOG_DIR"

# Set log and PID file paths
LOGFILE="$LOG_DIR/frontend$PORT.log"
DEBUGLOG="$LOG_DIR/frontend${PORT}_debug.log"
PIDFILE="$STORAGE/pid"

# Check if port is already in use
if lsof -ti:$PORT > /dev/null 2>&1; then
  echo "[ERROR] Port $PORT is already in use, please terminate the related process" | tee -a "$DEBUGLOG"
  echo "Use command: lsof -ti:$PORT | xargs kill -9" | tee -a "$DEBUGLOG"
  exit 1
fi

# Check if binary file exists
FRONTEND_BIN="$SCRIPT_DIR/frontend"
if [ ! -f "$FRONTEND_BIN" ] || [ ! -x "$FRONTEND_BIN" ]; then
  echo "[ERROR] Frontend server binary does not exist or has no execution permission: $FRONTEND_BIN" | tee -a "$DEBUGLOG"
  exit 1
fi

# Log startup information to debug log
echo "====================================" >> "$DEBUGLOG"
echo "Start time: $(date)" >> "$DEBUGLOG"
echo "Working directory: $(pwd)" >> "$DEBUGLOG"
echo "Script directory: $SCRIPT_DIR" >> "$DEBUGLOG"
echo "Project root directory: $PROJECT_ROOT" >> "$DEBUGLOG"
echo "Frontend binary: $FRONTEND_BIN" >> "$DEBUGLOG"
echo "Storage directory: $STORAGE" >> "$DEBUGLOG"
echo "Log file: $LOGFILE" >> "$DEBUGLOG"
echo "PID file: $PIDFILE" >> "$DEBUGLOG"
echo "Load balancer gRPC port: $LB_PORT" >> "$DEBUGLOG"
echo "====================================" >> "$DEBUGLOG"

# Generate command (without redirection)
CMD="$FRONTEND_BIN -p $PORT -c $COORD -l $LB_PORT"
echo "[INFO] Starting Frontend Server: $CMD" | tee -a "$DEBUGLOG"

# Start in background, write output to log
nohup $CMD > "$LOGFILE" 2>&1 &

# Save PID for later termination
NEWPID=$!
echo $NEWPID > "$PIDFILE"
echo "[INFO] Frontend Server started with PID: $NEWPID (log: $LOGFILE)" | tee -a "$DEBUGLOG"

# Verify if process started successfully
sleep 1
if ! ps -p $NEWPID > /dev/null; then
  echo "[ERROR] Frontend server process failed to start! Please check the log: $LOGFILE" | tee -a "$DEBUGLOG"
  # Check the last few lines of the log file
  echo "[DEBUG] Last 10 lines of log:" >> "$DEBUGLOG"
  tail -n 10 "$LOGFILE" >> "$DEBUGLOG" 2>&1
  rm -f "$PIDFILE"  # Delete invalid PID file
  exit 1
else
  # Wait to confirm if server correctly bound to port
  sleep 2
  if lsof -ti:$PORT > /dev/null 2>&1; then
    echo "[INFO] Frontend server successfully bound to port $PORT" | tee -a "$DEBUGLOG"
    
    # Try to send test request to load balancer
    echo "[DEBUG] Attempting to connect to load balancer gRPC port $LB_PORT..." >> "$DEBUGLOG"
    nc -z -w 2 localhost $LB_PORT
    if [ $? -eq 0 ]; then
      echo "[INFO] Successfully connected to load balancer gRPC port $LB_PORT" | tee -a "$DEBUGLOG"
    else
      echo "[WARNING] Unable to connect to load balancer gRPC port $LB_PORT! Heartbeat may not work properly" | tee -a "$DEBUGLOG"
    fi
    
    echo "[INFO] Frontend server startup complete, initializing heartbeat sending..." | tee -a "$DEBUGLOG"
    exit 0
  else
    echo "[WARNING] Frontend server has started (PID: $NEWPID), but port $PORT is not detected as occupied" | tee -a "$DEBUGLOG"
    echo "[WARNING] Server may be starting up or failed to start, please check the log: $LOGFILE" | tee -a "$DEBUGLOG"
    exit 0  # Still return success, as process has started
  fi
fi