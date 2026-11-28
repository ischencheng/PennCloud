#include "load_balancer.h"
#include "utils.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#include "constants.h"
#include <iostream>
#include <sstream>
#include <cstring>
#include <algorithm>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <sys/select.h>

LoadBalancer::LoadBalancer(int port, const std::string& coordinator_address)
    : port_(port), serverSocket_(-1), running_(false), coordinator_address_(coordinator_address) {
        grpc_port_ = getGRPCPort(std::to_string(port));
        // Assume the load balancer runs on the same host as the coordinator and workers.
        // You can refine this to fetch the actual local IP if needed.
        grpc_ip = "127.0.0.1";
    }

LoadBalancer::~LoadBalancer() {
    stop();
}

bool LoadBalancer::start() {
    // Create socket
    serverSocket_ = socket(AF_INET, SOCK_STREAM, 0);
    if (serverSocket_ < 0) {
        std::cerr << "Failed to create socket" << std::endl;
        return false;
    }
    
    // Set socket options
    int opt = 1;
    if (setsockopt(serverSocket_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        std::cerr << "Failed to set socket options" << std::endl;
        close(serverSocket_);
        return false;
    }
    
    // Bind socket
    struct sockaddr_in address;
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = INADDR_ANY;
    address.sin_port = htons(port_);
    
    if (bind(serverSocket_, (struct sockaddr*)&address, sizeof(address)) < 0) {
        std::cerr << "Failed to bind socket" << std::endl;
        close(serverSocket_);
        return false;
    }
    
    // Listen for connections
    if (listen(serverSocket_, server_const::MAX_CONNECTIONS) < 0) {
        std::cerr << "Failed to listen on socket" << std::endl;
        close(serverSocket_);
        return false;
    }
    
    // Start accepting connections
    running_ = true;
    acceptThread_ = std::thread(&LoadBalancer::acceptConnections, this);
    
    // Start health checks
    healthCheckThread_ = std::thread(&LoadBalancer::performHealthChecks, this);
    
    std::cout << "Load balancer started on port " << port_ << std::endl;
    
    startGRPCServer();
    registerWithCoordinator();

    return true;
}

void LoadBalancer::stop() {
    if (running_) {
        running_ = false;
        
        // Close server socket to break the accept loop
        if (serverSocket_ >= 0) {
            printf("close(serverSocket_) is called\n");
            close(serverSocket_);
            printf("close(serverSocket_) is done\n");
            serverSocket_ = -1;
        }
        
        // Wait for threads to finish
        if (acceptThread_.joinable()) {
            printf("acceptThread_.join is called\n");
            acceptThread_.join();
            printf("acceptThread_.join is done\n");
        }
        
        if (healthCheckThread_.joinable()) {
            printf("healthCheckThread_.join is called\n");
            healthCheckThread_.join();
            printf("healthCheckThread_.join is done\n");
        }
        
        std::cout << "Load balancer stopped" << std::endl;

        if (grpc_server_) {
            grpc_server_->Shutdown();
            grpc_server_ = nullptr;
        }
    }
}

void LoadBalancer::addServer(const std::string& host, int port) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    // Check if server already exists
    for (const auto& server : servers_) {
        if (server.host == host && server.port == port) {
            return;
        }
    }
    
    // Add new server
    servers_.emplace_back(host, port);
    
    std::cout << "Added server " << host << ":" << port << std::endl;
}

void LoadBalancer::removeServer(const std::string& host, int port) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    servers_.erase(
        std::remove_if(servers_.begin(), servers_.end(),
                      [&](const ServerInfo& server) {
                          return server.host == host && server.port == port;
                      }),
        servers_.end());
    
    std::cout << "Removed server " << host << ":" << port << std::endl;
}

std::vector<ServerInfo> LoadBalancer::getServers() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return servers_;
}

void LoadBalancer::acceptConnections() {
    while (running_) {
        struct sockaddr_in clientAddr;
        socklen_t clientAddrLen = sizeof(clientAddr);
        
        // Accept a new connection
        int clientSocket = accept(serverSocket_, (struct sockaddr*)&clientAddr, &clientAddrLen);
        
        if (clientSocket < 0) {
            // Check if load balancer is shutting down
            if (!running_) {
                break;
            }
            
            std::cerr << "Failed to accept connection" << std::endl;
            continue;
        }
        
        // Create a new thread to handle the client
        std::thread clientThread(&LoadBalancer::handleClient, this, clientSocket);
        clientThread.detach();
    }
}

void LoadBalancer::performHealthChecks() {
    const int checkIntervalMs = 3000;
    const int heartbeatTimeoutSec = 12;   // frontends ping every 5 s

    while (running_) {
        // Probe without holding the lock: a slow probe must not block
        // chooseServer() for incoming clients.
        std::vector<std::pair<std::string, int>> targets;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& server : servers_) targets.emplace_back(server.host, server.port);
        }
        std::vector<bool> reachable;
        for (const auto& [host, port] : targets) {
            reachable.push_back(isServerAlive(ServerInfo(host, port)));
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto now = std::chrono::system_clock::now();
            for (size_t i = 0; i < targets.size(); ++i) {
                for (auto& server : servers_) {
                    if (server.host != targets[i].first || server.port != targets[i].second) continue;
                    long age = std::chrono::duration_cast<std::chrono::seconds>(now - server.lastHeartbeat).count();
                    bool alive = reachable[i] && age <= heartbeatTimeoutSec;
                    if (alive != server.alive) {
                        std::cout << "[HealthCheck] " << server.host << ":" << server.port
                                  << (alive ? " is back online" : " is offline")
                                  << " (heartbeat age " << age << "s, probe "
                                  << (reachable[i] ? "ok" : "failed") << ")" << std::endl;
                    }
                    server.alive = alive;
                }
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(checkIntervalMs));
    }
}

void LoadBalancer::handleClient(int clientSocket) {
    // Read the HTTP request (we need this to parse the path)
    char buffer[8192] = {0};
    ssize_t bytesRead = recv(clientSocket, buffer, sizeof(buffer) - 1, 0);
    if (bytesRead <= 0) {
        close(clientSocket);
        return;
    }
    std::string request(buffer, bytesRead);

    std::string host;
    int port = 0;
    if (!chooseServer(host, port)) {
        static const std::string body =
            "<html><head><title>503 Service Unavailable</title></head>"
            "<body><h1>503 Service Unavailable</h1></body></html>";
        std::string response =
            "HTTP/1.1 503 Service Unavailable\r\n"
            "Content-Type: text/html\r\n"
            "Content-Length: " + std::to_string(body.size()) + "\r\n"
            "Connection: close\r\n"
            "\r\n" + body;
        send(clientSocket, response.c_str(), response.size(), MSG_NOSIGNAL);
        close(clientSocket);
        return;
    }

    // Extract the path from the request line
    std::string path = "/";
    size_t pathStart = request.find(' ');
    if (pathStart != std::string::npos) {
        size_t pathEnd = request.find(' ', pathStart + 1);
        if (pathEnd != std::string::npos) {
            path = request.substr(pathStart + 1, pathEnd - pathStart - 1);
        }
    }
    if (path.empty() || path[0] != '/') path = "/";

    // Redirect to the hostname the client used to reach us (it is what the
    // client can resolve); fall back to the configured frontend host.
    std::string redirectHost = host;
    std::string lower = toLower(request);
    size_t h = lower.find("\r\nhost:");
    if (h != std::string::npos) {
        size_t start = h + 7;
        size_t end = request.find("\r\n", start);
        std::string value = trim(request.substr(start, end - start));
        if (!value.empty() && value[0] == '[') {
            size_t close = value.find(']');
            if (close != std::string::npos) redirectHost = value.substr(0, close + 1);
        } else if (!value.empty()) {
            redirectHost = value.substr(0, value.find(':'));
        }
    }

    std::string location = "http://" + redirectHost + ":" + std::to_string(port) + path;
    std::string response =
        "HTTP/1.1 302 Found\r\n"
        "Location: " + location + "\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n"
        "\r\n";
    send(clientSocket, response.c_str(), response.size(), MSG_NOSIGNAL);
    close(clientSocket);
}

// Picks the next live server round-robin. Copies host/port out so the caller
// never holds a pointer into servers_, which ServerPing may grow.
bool LoadBalancer::chooseServer(std::string& host, int& port) {
    std::lock_guard<std::mutex> lock(mutex_);

    std::vector<ServerInfo*> aliveServers;
    for (auto& server : servers_) {
        if (server.alive) {
            aliveServers.push_back(&server);
        }
    }
    if (aliveServers.empty()) {
        return false;
    }

    ServerInfo* chosen = aliveServers[nextServerIndex_++ % aliveServers.size()];
    chosen->totalRequests++;
    host = chosen->host;
    port = chosen->port;
    return true;
}

bool LoadBalancer::isServerAlive(const ServerInfo& server) {
    // Create socket
    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        return false;
    }
    
    // Set socket timeout
    struct timeval timeout;
    timeout.tv_sec = 1;  // 1 second timeout
    timeout.tv_usec = 0;
    
    if (setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0 ||
        setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
        close(sockfd);
        return false;
    }
    
    // Resolve host
    struct hostent* serverEnt = gethostbyname(server.host.c_str());
    if (serverEnt == nullptr) {
        close(sockfd);
        return false;
    }
    
    // Set up server address
    struct sockaddr_in serverAddr;
    memset(&serverAddr, 0, sizeof(serverAddr));
    serverAddr.sin_family = AF_INET;
    memcpy(&serverAddr.sin_addr.s_addr, serverEnt->h_addr, serverEnt->h_length);
    serverAddr.sin_port = htons(server.port);
    
    // Connect to server
    if (connect(sockfd, (struct sockaddr*)&serverAddr, sizeof(serverAddr)) < 0) {
        close(sockfd);
        return false;
    }
    
    // Send a simple HTTP request
    const char* request = "HEAD / HTTP/1.1\r\nHost: localhost\r\n\r\n";
    if (send(sockfd, request, strlen(request), 0) < 0) {
        close(sockfd);
        return false;
    }
    
    // Receive response
    char buffer[1024];
    ssize_t bytesRead = recv(sockfd, buffer, sizeof(buffer) - 1, 0);
    
    close(sockfd);
    
    // If we received any data, the server is alive
    return bytesRead > 0;
}

void LoadBalancer::forwardToServer(int clientSocket, const ServerInfo& server) {
    // Create socket to server
    int serverSocket = socket(AF_INET, SOCK_STREAM, 0);
    if (serverSocket < 0) {
        close(clientSocket);
        return;
    }
    
    // Resolve host
    struct hostent* serverEnt = gethostbyname(server.host.c_str());
    if (serverEnt == nullptr) {
        close(clientSocket);
        close(serverSocket);
        return;
    }
    
    // Set up server address
    struct sockaddr_in serverAddr;
    memset(&serverAddr, 0, sizeof(serverAddr));
    serverAddr.sin_family = AF_INET;
    memcpy(&serverAddr.sin_addr.s_addr, serverEnt->h_addr, serverEnt->h_length);
    serverAddr.sin_port = htons(server.port);
    
    // Connect to server
    if (connect(serverSocket, (struct sockaddr*)&serverAddr, sizeof(serverAddr)) < 0) {
        close(clientSocket);
        close(serverSocket);
        
        // Update server status
        const_cast<ServerInfo&>(server).alive = false;
        return;
    }
    
    // Set up for select()
    fd_set readSet;
    int maxFd = std::max(clientSocket, serverSocket) + 1;
    
    // Set non-blocking mode for both sockets
    int flags;
    
    flags = fcntl(clientSocket, F_GETFL, 0);
    fcntl(clientSocket, F_SETFL, flags | O_NONBLOCK);
    
    flags = fcntl(serverSocket, F_GETFL, 0);
    fcntl(serverSocket, F_SETFL, flags | O_NONBLOCK);
    
    // Buffer for data transfer
    char buffer[8192];
    bool clientClosed = false;
    bool serverClosed = false;
    
    // Forward data between client and server
    while (!clientClosed && !serverClosed) {
        FD_ZERO(&readSet);
        
        if (!clientClosed) {
            FD_SET(clientSocket, &readSet);
        }
        
        if (!serverClosed) {
            FD_SET(serverSocket, &readSet);
        }
        
        // Wait for activity
        struct timeval timeout;
        timeout.tv_sec = 60;  // 60 seconds timeout
        timeout.tv_usec = 0;
        
        int activity = select(maxFd, &readSet, nullptr, nullptr, &timeout);
        
        if (activity < 0) {
            break;
        }
        
        if (activity == 0) {
            // Timeout
            break;
        }
        
        // Check for data from client
        if (FD_ISSET(clientSocket, &readSet)) {
            ssize_t bytesRead = recv(clientSocket, buffer, sizeof(buffer), 0);
            
            if (bytesRead <= 0) {
                clientClosed = true;
            } else {
                // Forward data to server
                send(serverSocket, buffer, bytesRead, 0);
            }
        }
        
        // Check for data from server
        if (FD_ISSET(serverSocket, &readSet)) {
            ssize_t bytesRead = recv(serverSocket, buffer, sizeof(buffer), 0);
            
            if (bytesRead <= 0) {
                serverClosed = true;
            } else {
                // Forward data to client
                send(clientSocket, buffer, bytesRead, 0);
            }
        }
    }
    
    // Cleanup
    close(clientSocket);
    close(serverSocket);
    
    // Update server status
    const_cast<ServerInfo&>(server).activeConnections--;
} 

Status LoadBalancer::WatchLoadBalancerInfo(grpc::ServerContext *context, const Empty *request, ServerWriter<LoadBalancerInfo>* writer) {
    while (running_) {
        LoadBalancerInfo info;
        
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& server : servers_) {
                auto* server_info = info.add_servers();
                server_info->set_host(server.host);
                server_info->set_port(server.port);
                server_info->set_alive(server.alive.load());
                server_info->set_active_connections(server.activeConnections.load());
                server_info->set_total_requests(server.totalRequests.load());
                
                auto heartbeat_time = std::chrono::duration_cast<std::chrono::milliseconds>(
                    server.lastHeartbeat.time_since_epoch()).count();
                server_info->set_last_heartbeat_ms(heartbeat_time);
                
                server_info->set_cpu_usage(server.cpuUsage);
                server_info->set_memory_usage(server.memoryUsage);
            }
        }
        
        if (!writer->Write(info)) {
            break;
        }
        
        std::this_thread::sleep_for(std::chrono::seconds(10));
    }

    return Status::OK;
}

void LoadBalancer::startGRPCServer() {
    std::string server_address = "0.0.0.0:" + std::to_string(grpc_port_);
    grpc::ServerBuilder builder;
    builder.AddListeningPort(server_address, grpc::InsecureServerCredentials());
    builder.RegisterService(this);
    grpc_server_ = builder.BuildAndStart();
    std::cout << "Load balancer gRPC server listening on " << server_address << std::endl;
    std::thread([this]() {
        if (grpc_server_) {
            grpc_server_->Wait();
        }
    }).detach();
}

void LoadBalancer::registerWithCoordinator() {
    // parse the coordinator address
    std::string coord_ip = coordinator_address_;
    std::string coord_port = "8000"; // default value
    
    size_t colon_pos = coordinator_address_.find(':');
    if (colon_pos != std::string::npos) {
        coord_ip = coordinator_address_.substr(0, colon_pos);
        coord_port = coordinator_address_.substr(colon_pos + 1);
    }
    
    // calculate the gRPC port
    int grpc_coord_port = getGRPCPort(coord_port);
    std::string grpc_coord_addr = coord_ip + ":" + std::to_string(grpc_coord_port);
    
    std::cout << "[Debug] Connecting to coordinator gRPC at: " << grpc_coord_addr << std::endl;
    
    auto channel = grpc::CreateChannel(grpc_coord_addr, grpc::InsecureChannelCredentials());
    coordinator_stub_ = CoordinatorService::NewStub(channel);

    RegisterLoadBalancerReq request;
    request.set_load_balancer_id("load_balancer_1");
    
    // ensure the correct IP address is used
    char hostname[1024];
    gethostname(hostname, 1024);
    struct hostent* he = gethostbyname(hostname);
    if (he) {
        char* ip = inet_ntoa(*(struct in_addr*)he->h_addr);
        request.set_ip(ip);
        std::cout << "[Debug] Setting load balancer IP to: " << ip << std::endl;
    } else {
        // if the parsing fails, use the default IP
        request.set_ip(grpc_ip);
        std::cout << "[Debug] Using default IP: " << grpc_ip << std::endl;
    }
    
    // ensure the correct gRPC port is sent
    request.set_port(std::to_string(grpc_port_));
    std::cout << "[Debug] Registering load balancer with port: " << grpc_port_ << std::endl;

    RegisterLoadBalancerResp response;
    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    
    grpc::Status status = coordinator_stub_->RegisterLoadBalancer(&context, request, &response);
    if (status.ok()) {
        std::cout << "[Debug] Load balancer registered with coordinator successfully" << std::endl;
    } else {
        std::cerr << "[Error] Failed to register with coordinator: "
                  << status.error_code() << " - " << status.error_message() << std::endl;
    }
}

void LoadBalancer::deregisterFromCoordinator() {
    if (!coordinator_stub_) {
        auto channel = grpc::CreateChannel(coordinator_address_, grpc::InsecureChannelCredentials());
        coordinator_stub_ = CoordinatorService::NewStub(channel);
    }

    kvs::DeregisterLoadBalancerReq request;
    request.set_load_balancer_id("load_balancer_1");

    kvs::DeregisterLoadBalancerResp response;
    grpc::ClientContext context;
    grpc::Status status = coordinator_stub_->DeregisterLoadBalancer(&context, request, &response);

    if (!status.ok()) {
        std::cerr << "Failed to deregister from coordinator: " << status.error_message() << std::endl;
    } else {
        std::cout << "Successfully deregistered from coordinator" << std::endl;
    }
}

Status LoadBalancer::GetLoadBalancerInfo(grpc::ServerContext *context, const Empty *request, LoadBalancerInfo *response) {
    // fill in the server information
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& server : servers_) {
            auto* server_info = response->add_servers();
            server_info->set_host(server.host);
            server_info->set_port(server.port);
            server_info->set_alive(server.alive.load());
            server_info->set_active_connections(server.activeConnections.load());
            server_info->set_total_requests(server.totalRequests.load());
            
            auto heartbeat_time = std::chrono::duration_cast<std::chrono::milliseconds>(
                server.lastHeartbeat.time_since_epoch()).count();
            server_info->set_last_heartbeat_ms(heartbeat_time);
            
            server_info->set_cpu_usage(server.cpuUsage);
            server_info->set_memory_usage(server.memoryUsage);
        }
    }
    
    std::cout << "[Debug] GetLoadBalancerInfo called, returning " 
              << response->servers_size() << " servers" << std::endl;
    
    return Status::OK;
}

Status LoadBalancer::ServerPing(grpc::ServerContext *context, const ServerPingReq *request, ServerPingResp *response) {
    std::cout << "[ServerPing] Received ping from port " << request->port() << std::endl;
    
    int server_port = request->port();
    bool serverFound = false;
    
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& server : servers_) {
            if (server.port == server_port) {
                server.lastHeartbeat = std::chrono::system_clock::now();
                server.alive = true;  // Immediately mark as alive upon receiving ping
                serverFound = true;
                response->set_ok(true);
                break;
            }
        }
        
        // if the server is not found in the list, automatically add it
        if (!serverFound) {
            std::cout << "[ServerPing] New server detected on port " << server_port << ", adding to server list" << std::endl;
            // assume the server is running on the local host
            ServerInfo newServer("localhost", server_port);
            newServer.lastHeartbeat = std::chrono::system_clock::now();
            newServer.alive = true;
            servers_.push_back(newServer);
            serverFound = true;
            response->set_ok(true);
            std::cout << "[ServerPing] Added server localhost:" << server_port << " to load balancer" << std::endl;
        }
    }
    
    if (!serverFound) {
        response->set_ok(false);
    }
    
    return Status::OK;
}