#!/bin/bash

# Script to forcefully terminate the entire distributed system
# Including: Coordinator, Worker Nodes, Frontend Servers, Load Balancer, SMTP Server

# Usage: kill_all.sh [--clean]   (--clean also deletes all stored data)

# Define project root
PROJECT_ROOT="$(dirname "$(readlink -f "$0")")"

CLEAN_DATA=0
if [ "$1" = "--clean" ]; then
    CLEAN_DATA=1
fi

# Display colored output
GREEN="\033[0;32m"
RED="\033[0;31m"
YELLOW="\033[0;33m"
BLUE="\033[0;34m"
BOLD="\033[1m"
RESET="\033[0m"

echo -e "${BOLD}${BLUE}======================================================${RESET}"
echo -e "${BOLD}${BLUE}     KVS Distributed System Termination Tool v1.0     ${RESET}"
echo -e "${BOLD}${BLUE}======================================================${RESET}"
echo ""
echo -e "${YELLOW}This tool will forcefully terminate all system components:${RESET}"
echo -e "  - Coordinator (Coordinator)"
echo -e "  - Worker Nodes (Workers)"
echo -e "  - Frontend Servers (Frontend Servers)"
echo -e "  - Load Balancer (Load Balancer)"
echo -e "  - SMTP Server (SMTP Server)"
echo ""

# Check if required tools exist
for cmd in lsof pkill ps nc; do
    if ! command -v ${cmd} &>/dev/null; then
        echo -e "${RED}Error: Command ${cmd} not found${RESET}"
        exit 1
    fi
done

# System component port ranges
COORDINATOR_PORTS="8000 8100"
WORKER_PORTS="8001 8002 8003 8004 8101 8102 8103 8104"
FRONTEND_PORTS="9000 9001 9002 9003"
SMTP_PORTS="2500 2525"
ALL_PORTS="$COORDINATOR_PORTS $WORKER_PORTS $FRONTEND_PORTS $SMTP_PORTS"

# Stops processes whose command line matches an extended regex: SIGTERM first
# (workers checkpoint on SIGTERM), SIGKILL after 3 seconds. Patterns are
# anchored on the binary name so an editor or a shell whose arguments merely
# mention "worker" or "frontend" is left alone.
stop_matching() {
    pkill -TERM -f "$1" 2>/dev/null
    for _ in $(seq 10); do
        pgrep -f "$1" >/dev/null 2>&1 || return 0
        sleep 0.3
    done
    pkill -KILL -f "$1" 2>/dev/null
}

stop_pid() {
    kill "$1" 2>/dev/null || return 0
    for _ in $(seq 10); do
        kill -0 "$1" 2>/dev/null || return 0
        sleep 0.3
    done
    kill -9 "$1" 2>/dev/null || true
}

# 1. Terminate coordinator process
echo -e "\n${BOLD}${YELLOW}[1/5] Terminating coordinator process...${RESET}"
stop_matching '(^|/)coordinator -p'

# Check coordinator ports
for PORT in $COORDINATOR_PORTS; do
    if nc -z localhost $PORT 2>/dev/null; then
        echo -e "  Port ${PORT}: ${RED}Still in use, attempting forced termination...${RESET}"
        lsof -i:$PORT -t 2>/dev/null | xargs -r kill -9 2>/dev/null
    else
        echo -e "  Port ${PORT}: ${GREEN}Released${RESET}"
    fi
done

# 2. Terminate worker nodes
echo -e "\n${BOLD}${YELLOW}[2/5] Terminating worker node processes...${RESET}"

# Terminate through PID files
for i in {1..4}; do
    if [ -f "KVS/data/worker$i/pid" ]; then
        echo -e "  Terminating worker$i through PID file"
        PID=$(cat "KVS/data/worker$i/pid")
        stop_pid $PID
        rm -f "KVS/data/worker$i/pid"
    fi
done

# Use pkill to terminate all worker nodes
stop_matching '(^|/)worker -p'

# Check worker node ports
for PORT in $WORKER_PORTS; do
    if nc -z localhost $PORT 2>/dev/null; then
        echo -e "  Port ${PORT}: ${RED}Still in use, attempting forced termination...${RESET}"
        lsof -i:$PORT -t 2>/dev/null | xargs -r kill -9 2>/dev/null
    else
        echo -e "  Port ${PORT}: ${GREEN}Released${RESET}"
    fi
done

# 3. Terminate frontend servers
echo -e "\n${BOLD}${YELLOW}[3/5] Terminating frontend server processes...${RESET}"

# Terminate frontend servers through PID files
for PORT in $FRONTEND_PORTS; do
    if [ -f "frontend/data/frontend$PORT/pid" ]; then
        echo -e "  Terminating frontend server (port $PORT) through PID file"
        PID=$(cat "frontend/data/frontend$PORT/pid")
        stop_pid $PID
        rm -f "frontend/data/frontend$PORT/pid"
    fi
done

# Use pkill to terminate all frontend servers
stop_matching '(^|/)frontend -p'

# Check frontend server ports
for PORT in $FRONTEND_PORTS; do
    if nc -z localhost $PORT 2>/dev/null; then
        echo -e "  Port ${PORT}: ${RED}Still in use, attempting forced termination...${RESET}"
        lsof -i:$PORT -t 2>/dev/null | xargs -r kill -9 2>/dev/null
    else
        echo -e "  Port ${PORT}: ${GREEN}Released${RESET}"
    fi
done

# 4. Terminate SMTP server
echo -e "\n${BOLD}${YELLOW}[4/5] Terminating SMTP server process...${RESET}"

# Terminate SMTP server through PID file
if [ -f "webmail/data/smtp.pid" ]; then
    echo -e "  Terminating SMTP server through PID file"
    PID=$(cat "webmail/data/smtp.pid")
    stop_pid $PID
    rm -f "webmail/data/smtp.pid"
fi

# Use pkill to terminate all SMTP servers
stop_matching '(^|/)smtp -p'

# Check SMTP server ports
for PORT in $SMTP_PORTS; do
    if nc -z localhost $PORT 2>/dev/null; then
        echo -e "  Port ${PORT}: ${RED}Still in use, attempting forced termination...${RESET}"
        lsof -i:$PORT -t 2>/dev/null | xargs -r kill -9 2>/dev/null
    else
        echo -e "  Port ${PORT}: ${GREEN}Released${RESET}"
    fi
done

# 5. Check and attempt final port cleanup
echo -e "\n${BOLD}${YELLOW}[5/5] Final check of all ports...${RESET}"
FREE_PORTS=0
USED_PORTS=0

for PORT in $ALL_PORTS; do
    if nc -z localhost $PORT 2>/dev/null; then
        echo -e "  Port ${PORT}: ${RED}Still occupied${RESET}"
        echo -e "  Attempting final forced termination..."
        lsof -i:$PORT -t 2>/dev/null | xargs -r kill -9 2>/dev/null
        sleep 0.5
        
        if ! nc -z localhost $PORT 2>/dev/null; then
            echo -e "  Port ${PORT}: ${GREEN}Successfully released${RESET}"
            ((FREE_PORTS++))
        else
            echo -e "  Port ${PORT}: ${RED}Cannot be released, may need system restart${RESET}"
            ((USED_PORTS++))
        fi
    else
        echo -e "  Port ${PORT}: ${GREEN}Available${RESET}"
        ((FREE_PORTS++))
    fi
done

# 6. Stored data is kept so the cluster can restart where it left off;
# pass --clean to wipe checkpoints and WAL files as well.
if [ "$CLEAN_DATA" = "1" ]; then
    echo -e "\n${BOLD}${YELLOW}[6/6] Cleaning checkpoints and WAL files...${RESET}"
    bash "${PROJECT_ROOT}/KVS/clean_checkpoints.sh"
    CLEANUP_SUMMARY="${GREEN}Completed${RESET}"
else
    echo -e "\n${BOLD}${YELLOW}[6/6] Keeping checkpoints and WAL files (use --clean to delete them)${RESET}"
    CLEANUP_SUMMARY="${YELLOW}Skipped (data kept)${RESET}"
fi

# 7. Operation summary
echo -e "\n${BOLD}${BLUE}======================================================${RESET}"
echo -e "${BOLD}${BLUE}                   Operation Summary                 ${RESET}"
echo -e "${BOLD}${BLUE}======================================================${RESET}"
echo -e "Ports released: ${GREEN}${FREE_PORTS}${RESET}"
echo -e "Ports that couldn't be released: ${RED}${USED_PORTS}${RESET}"
echo -e "Checkpoint file cleanup: ${CLEANUP_SUMMARY}"

if [ $USED_PORTS -gt 0 ]; then
    echo -e "\n${YELLOW}Warning: Some ports are still occupied. You may need to restart the system to fully release them.${RESET}"
    echo -e "You can try running the following command to see which processes are still occupying ports:"
    echo -e "  sudo lsof -i:8000-9100 -i:2500-2525 | grep LISTEN"
    exit 1
else
    echo -e "\n${GREEN}Successfully terminated all components of the distributed system!${RESET}"
    exit 0
fi 