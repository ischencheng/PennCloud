#ifndef LOAD_BALANCER_H
#define LOAD_BALANCER_H

#include <string>
#include <vector>
#include <unordered_map>
#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>
#include <utility>
#include <type_traits>
#include <optional>
#include <memory>
#include <functional>
#include <grpcpp/grpcpp.h>

#include "../../KVS/gen/kvs.grpc.pb.h"
#include "../../KVS/util.h"

using grpc::Channel;
using grpc::ClientContext;
using grpc::Status;
using grpc::Server;
using grpc::ServerBuilder;
using grpc::ServerContext;
using grpc::ServerWriter;
using grpc::ClientReader;

using kvs::CoordinatorService;
using kvs::RegisterReq;
using kvs::RegisterResp;
using kvs::DeregisterReq;
using kvs::DeregisterResp;
using kvs::PingReq;
using kvs::PingResp;
using kvs::Empty;
using kvs::ClusterInfo;
using kvs::LoadBalancerService;
using kvs::RegisterLoadBalancerReq;
using kvs::RegisterLoadBalancerResp;
using kvs::DeregisterLoadBalancerReq;
using kvs::DeregisterLoadBalancerResp;
using kvs::LoadBalancerInfo;
using kvs::ServerInfoProto;
using kvs::ServerPingReq;
using kvs::ServerPingResp;

// Server information structure
struct ServerInfo {
    std::string host;
    int port;
    std::atomic<bool> alive;
    std::atomic<int> activeConnections;
    std::atomic<int> totalRequests;
    std::chrono::system_clock::time_point lastHeartbeat;
    double cpuUsage;
    double memoryUsage;
    
    // Default constructor
    ServerInfo(const std::string& h, int p) 
        : host(h), port(p), alive(true), activeConnections(0), 
          totalRequests(0), lastHeartbeat(std::chrono::system_clock::now()),
          cpuUsage(0.0), memoryUsage(0.0) {}
    
    // Copy constructor
    ServerInfo(const ServerInfo& other)
        : host(other.host), port(other.port),
          alive(other.alive.load()),
          activeConnections(other.activeConnections.load()),
          totalRequests(other.totalRequests.load()),
          lastHeartbeat(other.lastHeartbeat),
          cpuUsage(other.cpuUsage), memoryUsage(other.memoryUsage) {}
    
    // Move constructor
    ServerInfo(ServerInfo&& other) noexcept
        : host(std::move(other.host)), port(other.port),
          alive(other.alive.load()),
          activeConnections(other.activeConnections.load()),
          totalRequests(other.totalRequests.load()),
          lastHeartbeat(other.lastHeartbeat),
          cpuUsage(other.cpuUsage), memoryUsage(other.memoryUsage) {}
    
    // Copy assignment operator
    ServerInfo& operator=(const ServerInfo& other) {
        if (this != &other) {
            host = other.host;
            port = other.port;
            alive.store(other.alive.load());
            activeConnections.store(other.activeConnections.load());
            totalRequests.store(other.totalRequests.load());
            lastHeartbeat = other.lastHeartbeat;
            cpuUsage = other.cpuUsage;
            memoryUsage = other.memoryUsage;
        }
        return *this;
    }
    
    // Move assignment operator
    ServerInfo& operator=(ServerInfo&& other) noexcept {
        if (this != &other) {
            host = std::move(other.host);
            port = other.port;
            alive.store(other.alive.load());
            activeConnections.store(other.activeConnections.load());
            totalRequests.store(other.totalRequests.load());
            lastHeartbeat = other.lastHeartbeat;
            cpuUsage = other.cpuUsage;
            memoryUsage = other.memoryUsage;
        }
        return *this;
    }
};

class LoadBalancer : public LoadBalancerService::Service {
public:
    // Constructor
    LoadBalancer(int port, const std::string& coordinator_address);
    
    // Destructor
    ~LoadBalancer();
    
    // Start the load balancer
    bool start();
    
    // Stop the load balancer
    void stop();
    
    // Add a server to the load balancer
    void addServer(const std::string& host, int port);
    
    // Remove a server from the load balancer
    void removeServer(const std::string& host, int port);
    
    // Get the list of servers
    std::vector<ServerInfo> getServers() const;

    void startGRPCServer();

    void registerWithCoordinator();
    void deregisterFromCoordinator();
    
private:
    // Server port
    int port_;
    
    // Server socket
    int serverSocket_;
    
    // Running flag
    std::atomic<bool> running_;
    
    // List of servers
    std::vector<ServerInfo> servers_;
    
    // Mutex for thread safety
    mutable std::mutex mutex_;
    
    // Thread for accepting connections
    std::thread acceptThread_;
    
    // Thread for health checks
    std::thread healthCheckThread_;
    
    // Accept incoming connections
    void acceptConnections();
    
    // Perform health checks on servers
    void performHealthChecks();
    
    // Handle a client connection
    void handleClient(int clientSocket);
    
    // Choose a server for a new connection (load balancing)
    bool chooseServer(std::string& host, int& port);
    size_t nextServerIndex_ = 0;   // round-robin cursor, guarded by mutex_
    
    // Check if a server is alive
    bool isServerAlive(const ServerInfo& server);
    
    // Forward a client connection to a server
    void forwardToServer(int clientSocket, const ServerInfo& server);

    Status WatchLoadBalancerInfo(grpc::ServerContext *context, const Empty *request, ServerWriter<LoadBalancerInfo>* writer);
    Status GetLoadBalancerInfo(grpc::ServerContext *context, const Empty *request, LoadBalancerInfo *response);

    Status ServerPing(grpc::ServerContext *context, const ServerPingReq *request, ServerPingResp *response);

    std::string coordinator_address_;

    std::unique_ptr<grpc::Server> grpc_server_;
    std::unique_ptr<CoordinatorService::Stub> coordinator_stub_;
    int grpc_port_;
    std::string grpc_ip;
};

#endif // LOAD_BALANCER_H 