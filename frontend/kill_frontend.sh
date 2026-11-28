#!/bin/bash
# Script for terminating frontend server processes

if [ "$#" -lt 1 ]; then
  echo "Usage: $0 <PORT>"
  exit 1
fi

PORT=$1
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
STORAGE="$SCRIPT_DIR/data/frontend$PORT"
PIDFILE="$STORAGE/pid"

# Set up unified log directory
LOG_DIR="$PROJECT_ROOT/logs"
mkdir -p "$LOG_DIR"
LOGFILE="$LOG_DIR/kill_frontend$PORT.log"
DEBUGLOG="$LOG_DIR/kill_frontend${PORT}_debug.log"

log_message() {
  local timestamp=$(date "+%Y-%m-%d %H:%M:%S")
  echo "[$timestamp] $1" | tee -a "$LOGFILE" -a "$DEBUGLOG"
}

log_debug() {
  local timestamp=$(date "+%Y-%m-%d %H:%M:%S")
  echo "[$timestamp] [DEBUG] $1" >> "$DEBUGLOG"
}

# Record debug information
log_debug "====================================="
log_debug "Execution time: $(date)"
log_debug "Working directory: $(pwd)"
log_debug "Script directory: $SCRIPT_DIR"
log_debug "Project root directory: $PROJECT_ROOT"
log_debug "Storage directory: $STORAGE"
log_debug "PID file: $PIDFILE"
log_debug "====================================="

log_message "[INFO] Attempting to terminate frontend server, port: $PORT"

# Check if port is in use
PORT_PID=$(lsof -ti:$PORT 2>/dev/null)
if [ -n "$PORT_PID" ]; then
  log_message "[INFO] Found port $PORT being used by process $PORT_PID"
else
  log_message "[INFO] Port $PORT is currently not in use"
fi

if [ -f "$PIDFILE" ]; then
  PID=$(cat "$PIDFILE")
  log_message "[INFO] Found frontend server via PID file (port: $PORT, PID: $PID)"
  
  # Check if PID is valid
  if ps -p $PID > /dev/null 2>&1; then
    log_message "[INFO] Process $PID is running"
    
    # Check if this is really a frontend server process
    PROC_CMD=$(ps -p $PID -o command= 2>/dev/null)
    log_debug "Command line for process $PID: $PROC_CMD"
    
    if echo "$PROC_CMD" | grep -q "frontend.*-p.*$PORT"; then
      log_message "[INFO] Confirmed process $PID is a frontend server (port: $PORT)"
    else
      log_message "[WARN] Process $PID may not be a frontend server process, but will still attempt to terminate it"
    fi
  else
    log_message "[WARN] Process $PID from PID file no longer exists"
    PID=""
  fi
  
  if [ -n "$PID" ]; then
    # Try to terminate the process normally
    log_message "[INFO] Attempting to terminate process $PID normally"
    kill $PID 2>/dev/null
    KILL_RESULT=$?
    
    if [ $KILL_RESULT -eq 0 ]; then
      log_message "[INFO] Termination signal sent to process $PID"
    else
      log_message "[WARN] Unable to send termination signal to process $PID, error code: $KILL_RESULT"
    fi
    
    # Wait 2 seconds and check if process is still running
    log_message "[INFO] Waiting 2 seconds to check if process has terminated"
    sleep 2
    
    # If process is still running, use force termination
    if ps -p $PID > /dev/null 2>&1; then
      log_message "[INFO] Process is still running, attempting force termination (PID: $PID)"
      kill -9 $PID 2>/dev/null
      KILL9_RESULT=$?
      
      if [ $KILL9_RESULT -eq 0 ]; then
        log_message "[INFO] Force termination signal sent to process $PID"
      else
        log_message "[WARN] Unable to send force termination signal to process $PID, error code: $KILL9_RESULT"
      fi
      
      # Verify process status again
      sleep 1
      if ps -p $PID > /dev/null 2>&1; then
        log_message "[ERROR] Process $PID is still running after force termination!"
      else
        log_message "[INFO] Process $PID has been successfully terminated"
      fi
    else
      log_message "[INFO] Process $PID has been terminated"
    fi
  fi
  
  # Remove PID file
  rm -f "$PIDFILE"
  log_message "[INFO] PID file removed: $PIDFILE"
fi

# Ensure port is no longer in use - even if PID file doesn't exist or PID termination failed
PORT_PID=$(lsof -ti:$PORT 2>/dev/null)
if [ -n "$PORT_PID" ]; then
  log_message "[INFO] Port $PORT is still in use by process: $PORT_PID, attempting to terminate..."
  kill -9 $PORT_PID 2>/dev/null
  sleep 1
  
  # Check again
  PORT_PID=$(lsof -ti:$PORT 2>/dev/null)
  if [ -n "$PORT_PID" ]; then
    log_message "[ERROR] Unable to free port $PORT, still in use by process $PORT_PID"
  else
    log_message "[INFO] Successfully freed port $PORT"
  fi
else
  log_message "[INFO] Port $PORT has been freed"
fi

# Find and terminate by process name and port number (as a backup method)
log_message "[INFO] Searching for possible frontend server processes using process name and port number..."

# Use more precise pattern matching to avoid killing other processes
PIDS=$(pgrep -f "frontend .* -p $PORT( |$)" 2>/dev/null)

if [ -n "$PIDS" ]; then
  log_message "[INFO] Found processes matching port $PORT: $PIDS"
  
  for PID in $PIDS; do
    log_message "[INFO] Sending termination signal to process $PID"
    kill -9 $PID 2>/dev/null
  done
  
  # Confirm all processes have been terminated
  sleep 1
  REMAINING=$(pgrep -f "frontend .* -p $PORT( |$)" 2>/dev/null)
  if [ -n "$REMAINING" ]; then
    log_message "[ERROR] Some frontend server processes are still not terminated: $REMAINING"
  else
    log_message "[INFO] All frontend server processes have been terminated"
  fi
else
  log_message "[INFO] No other frontend server processes matching port $PORT found"
fi

log_message "[INFO] Frontend server termination operation complete (port: $PORT)"

# Final confirmation that port is freed
PORT_PID=$(lsof -ti:$PORT 2>/dev/null)
if [ -n "$PORT_PID" ]; then
  log_message "[ERROR] Port $PORT is still in use by process $PORT_PID, cannot be fully freed"
  exit 1
else
  log_message "[INFO] Confirmed port $PORT has been completely freed"
  exit 0
fi 