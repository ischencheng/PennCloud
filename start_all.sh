#!/bin/bash

# KVS Distributed System Startup Script
# Start in correct order: Coordinator -> Worker Nodes -> Load Balancer -> Frontend Servers -> SMTP Server

# Display colored output
GREEN="\033[0;32m"
RED="\033[0;31m"
YELLOW="\033[0;33m"
BLUE="\033[0;34m"
BOLD="\033[1m"
RESET="\033[0m"

echo -e "${BOLD}${BLUE}======================================================${RESET}"
echo -e "${BOLD}${BLUE}       KVS Distributed System Startup Tool v1.1      ${RESET}"
echo -e "${BOLD}${BLUE}======================================================${RESET}"
echo ""

# Ensure log directory exists
mkdir -p logs

# Clean up old system processes
echo -e "${YELLOW}Checking and cleaning old processes...${RESET}"
if [ -f "kill_all.sh" ]; then
    ./kill_all.sh > /dev/null 2>&1
    echo -e "${GREEN}Old processes cleaned up${RESET}"
else
    echo -e "${RED}Warning: kill_all.sh not found, skipping cleanup step${RESET}"
fi

echo ""

# 1. Start coordinator
echo -e "${BOLD}${YELLOW}[1/5] Starting coordinator...${RESET}"
cd KVS
# Add GRPC_PORT environment variable to force coordinator to start gRPC service on port 8100
GRPC_PORT=8100 ./coordinator -p 8000 -h 127.0.0.1 -v > ../logs/coordinator.log 2>&1 &
COORDINATOR_PID=$!
mkdir -p data
echo $COORDINATOR_PID > data/coordinator.pid
echo -e "  Coordinator started (PID: ${COORDINATOR_PID})"
cd ..

# Wait for coordinator to fully start
echo -e "  Waiting for coordinator initialization (5 seconds)..."
sleep 5

# Check if coordinator is running normally
if ! ps -p $COORDINATOR_PID > /dev/null; then
    echo -e "  ${RED}Error: Coordinator startup failed${RESET}"
    echo -e "  Please check log: logs/coordinator.log"
    exit 1
else
    echo -e "  ${GREEN}Coordinator running normally${RESET}"
fi

# 2. Start worker nodes
echo -e "\n${BOLD}${YELLOW}[2/5] Starting worker nodes...${RESET}"

# Create worker node data directories
mkdir -p KVS/data/worker1 KVS/data/worker2 KVS/data/worker3 KVS/data/worker4

# Start worker nodes
cd KVS
./run_worker.sh 8001 127.0.0.1:8000 data/worker1 --verbose > ../logs/worker1.log 2>&1
sleep 1
./run_worker.sh 8002 127.0.0.1:8000 data/worker2 --verbose > ../logs/worker2.log 2>&1
sleep 1
./run_worker.sh 8003 127.0.0.1:8000 data/worker3 --verbose > ../logs/worker3.log 2>&1
sleep 1 
# ./run_worker.sh 8004 127.0.0.1:8000 data/worker4 --verbose > ../logs/worker4.log 2>&1
cd ..

echo -e "  ${GREEN}3 worker nodes started${RESET}"
echo -e "  Waiting for worker node registration (3 seconds)..."
sleep 3

# 3. Start load balancer
echo -e "\n${BOLD}${YELLOW}[3/5] Starting load balancer...${RESET}"
cd frontend
mkdir -p data/frontend9000
# Use 9100 as the load balancer gRPC port to match internally calculated port
nohup ./frontend -p 9000 -c 127.0.0.1:8000 -l 9100 -b -s ./frontend_servers.txt> ../logs/lb.log 2>&1 &
LB_PID=$!
echo $LB_PID > data/frontend9000/pid
echo -e "  ${GREEN}Load balancer started on port 9000 (PID: $LB_PID)${RESET}"
cd ..
sleep 2

# 4. Start frontend servers
echo -e "\n${BOLD}${YELLOW}[4/5] Starting frontend servers...${RESET}"
cd frontend

# Start frontend server 1 (port 9001)
mkdir -p data/frontend9001
nohup ./frontend -p 9001 -c 127.0.0.1:8000 -l 9100 > ../logs/frontend9001.log 2>&1 &
FE1_PID=$!
echo $FE1_PID > data/frontend9001/pid
echo -e "  ${GREEN}Frontend server 1 started on port 9001 (PID: $FE1_PID)${RESET}"

# Start frontend server 2 (port 9002)
mkdir -p data/frontend9002
nohup ./frontend -p 9002 -c 127.0.0.1:8000 -l 9100 > ../logs/frontend9002.log 2>&1 &
FE2_PID=$!
echo $FE2_PID > data/frontend9002/pid
echo -e "  ${GREEN}Frontend server 2 started on port 9002 (PID: $FE2_PID)${RESET}"

cd ..
sleep 2

# 5. Start SMTP server
echo -e "\n${BOLD}${YELLOW}[5/5] Starting SMTP server...${RESET}"
cd webmail
mkdir -p data
nohup ./smtp -p 2500 -c 127.0.0.1:8000 -v > ../logs/smtp.log 2>&1 &
SMTP_PID=$!
echo $SMTP_PID > data/smtp.pid
echo -e "  ${GREEN}SMTP server started on port 2500 (PID: $SMTP_PID)${RESET}"
cd ..
sleep 2

# Final check
echo -e "\n${BOLD}${BLUE}======================================================${RESET}"
echo -e "${BOLD}${BLUE}                System Startup Complete               ${RESET}"
echo -e "${BOLD}${BLUE}======================================================${RESET}"
echo -e "Coordinator: ${GREEN}Running (PID: $COORDINATOR_PID)${RESET}"
echo -e "Worker Nodes: ${GREEN}3 nodes started${RESET}"
echo -e "Load Balancer: ${GREEN}Running on port 9000${RESET}"
echo -e "Frontend Servers: ${GREEN}Running on ports 9001 and 9002${RESET}"
echo -e "SMTP Server: ${GREEN}Running on port 2500${RESET}"
echo -e "\n${YELLOW}System Access Methods:${RESET}"
echo -e "1. Admin Console: ${BLUE}http://localhost:8000/admin${RESET}"
echo -e "2. Frontend Interface: ${BLUE}http://localhost:9001/login${RESET} or ${BLUE}http://localhost:9002/login${RESET}"
echo -e "3. Via Load Balancer: ${BLUE}http://localhost:9000${RESET}"
echo -e "4. SMTP Service: ${BLUE}localhost:2500${RESET}"
echo -e "\n${YELLOW}Log Locations:${RESET}"
echo -e "- Coordinator: ${BLUE}logs/coordinator.log${RESET}"
echo -e "- Worker Nodes: ${BLUE}logs/worker*.log${RESET}"
echo -e "- Load Balancer: ${BLUE}logs/lb.log${RESET}"
echo -e "- Frontend Servers: ${BLUE}logs/frontend*.log${RESET}"
echo -e "- SMTP Server: ${BLUE}logs/smtp.log${RESET}"
echo -e "\n${YELLOW}Stop System:${RESET}"
echo -e "Run ${BLUE}./kill_all.sh${RESET} to terminate all system components" 