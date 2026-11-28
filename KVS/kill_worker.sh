#!/bin/bash
# Script for terminating KVS worker processes

if [ "$#" -lt 1 ]; then
  echo "Usage: $0 <WORKER_ID>"
  exit 1
fi

WORKER_ID=$1
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

# Set up unified log directory
LOG_DIR="$PROJECT_ROOT/logs"
mkdir -p "$LOG_DIR"

# Parse port number from worker_id (format usually worker1, worker2, etc.)
PORT=${WORKER_ID#worker}
if [[ ! "$PORT" =~ ^[0-9]+$ ]]; then
  PORT=$WORKER_ID
fi

# Set storage directory and PID file path
STORAGE="$SCRIPT_DIR/data/$WORKER_ID"
PIDFILE="$STORAGE/pid"
LOGFILE="$LOG_DIR/kill_worker$PORT.log"

log_message() {
  local timestamp=$(date "+%Y-%m-%d %H:%M:%S")
  echo "[$timestamp] $1" | tee -a "$LOGFILE"
}

log_message "[INFO] Attempting to terminate worker node $WORKER_ID (port: $PORT)"

if [ -f "$PIDFILE" ]; then
  PID=$(cat "$PIDFILE")
  log_message "[INFO] Found worker node process from PID file (PID: $PID)"
  
  # First send SIGTERM, wait up to 10 seconds
  kill $PID 2>/dev/null
  log_message "[INFO] SIGTERM sent to PID $PID, waiting for process to end itself..."

  for i in {1..20}; do  # 20 x 0.5s = 10 seconds
    if ! ps -p $PID > /dev/null 2>&1; then
      break
    fi
    sleep 0.5
  done

  # If still running, send SIGKILL
  if ps -p $PID > /dev/null 2>&1; then
    log_message "[INFO] Process still running, sending SIGKILL (PID: $PID)"
    kill -9 $PID 2>/dev/null
  else
    log_message "[INFO] Process has terminated normally"
  fi
  
  # Remove PID file
  rm -f "$PIDFILE"
  log_message "[INFO] PID file removed: $PIDFILE"
else
  # Use process name and port number to find and terminate
  log_message "[INFO] PID file not found, attempting to terminate using process name and port number..."
  
  # Use more precise pattern matching
  PIDS=$(pgrep -f "worker .* -p $PORT( |$)")
  
  if [ -n "$PIDS" ]; then
    log_message "[INFO] Found processes matching port $PORT: $PIDS"
    
    for PID in $PIDS; do
      log_message "[INFO] Sending termination signal to process $PID"
      kill $PID 2>/dev/null
      
      # Wait 2 seconds and check if process is still running
      sleep 2
      
      # If process is still running, use force termination
      if ps -p $PID > /dev/null 2>&1; then
        log_message "[INFO] Process still running, attempting force termination (PID: $PID)"
        kill -9 $PID 2>/dev/null
        
        # Check process status again
        sleep 1
        if ps -p $PID > /dev/null 2>&1; then
          log_message "[ERROR] Process $PID still running after force termination!"
        else
          log_message "[INFO] Process $PID successfully terminated"
        fi
      else
        log_message "[INFO] Process $PID terminated"
      fi
    done
  else
    # Last attempt, use looser matching
    log_message "[INFO] No exactly matching process found, trying with looser matching pattern..."
    PIDS=$(ps aux | grep "worker" | grep " -p *$PORT" | grep -v grep | awk '{print $2}')
    
    if [ -n "$PIDS" ]; then
      log_message "[INFO] Found processes with loose matching: $PIDS"
      
      for PID in $PIDS; do
        log_message "[INFO] Sending termination signal to process $PID"
        kill $PID 2>/dev/null
        
        # Wait and check
        sleep 2
        if ps -p $PID > /dev/null 2>&1; then
          log_message "[INFO] Attempting force termination of process $PID"
          kill -9 $PID 2>/dev/null
        else
          log_message "[INFO] Process $PID terminated"
        fi
      done
    else
      log_message "[WARN] No worker node process found (port: $PORT)"
    fi
  fi
fi

log_message "[INFO] Worker node termination operation complete (ID: $WORKER_ID, port: $PORT)"
 