#ifndef HTTP_SERVER_H
#define HTTP_SERVER_H

#include "constants.h" 
#include "request.h"
#include "response.h"
#include "store_client.h"
#include <string>
#include <unordered_map>
#include <functional>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>
#include <memory>

// Typedef for request handler function
typedef std::function<void(const Request&, Response&, StoreClient&)> RequestHandler;

// Maximum number of pending connections in the listen queue
// #define MAX_CONNECTIONS SERVER_MAX_CONNECTIONS
// constexpr int MAX_PENDING_CONNECTIONS = server_const::MAX_CONNECTIONS;

class HttpServer {
public:
    // Constructor
    HttpServer(int port, const std::string& coordinatorHost, int coordinatorPort);
    
    // Destructor
    ~HttpServer();
    
    // Start the server
    bool start();
    
    // Stop the server
    void stop();
    
    // Register a request handler for a specific path
    void registerHandler(const std::string& path, const RequestHandler& handler);
    
    // Set a custom store client (for testing)
    void setStoreClient(StoreClient* client);
    
    // Get server status information
    struct ServerStatus {
        int activeConnections;
        int totalRequests;
        double cpuUsage;
        double memoryUsage;
    };
    
    ServerStatus getStatus() const;
    
    // Get server port
    int getPort() const;
    
    // Get server host
    std::string getHost() const;

    // read the complete HTTP request (including the request body)
    enum class ReadResult { OK, CLOSED, TOO_LARGE, BAD_REQUEST };
    // Reads one request; bytes past its end stay in pending for the next one.
    ReadResult readFullRequest(int clientSocket, std::string& pending, std::string& rawReq);

    // Set load balancer port
    void setLoadBalancerPort(const int& port) { load_balancer_port_ = port; }

    // Get load balancer port
    int getLoadBalancerPort() const { return load_balancer_port_; }

private:
    // Server properties
    int port_;
    int serverSocket_;
    std::atomic<bool> running_;
    
    // Store client
    std::string coordinatorHost_;
    int coordinatorPort_;
    StoreClient* storeClient_;
    
    // Request handlers
    std::unordered_map<std::string, RequestHandler> handlers_;
    
    // Server thread pool
    std::vector<std::thread> workers_;
    
    // Server statistics
    std::atomic<int> activeConnections_;
    std::atomic<int> totalRequests_;
    
    // Thread for accepting new connections
    std::thread acceptThread_;
    
    // Mutex for thread safety
    std::mutex mutex_;

    int load_balancer_port_;
    
    // Find the correct handler for a request
    RequestHandler findHandler(const std::string& path);
    
    // Handle incoming connections
    void acceptConnections();
    
    // Handle a client connection
    void handleClient(int clientSocket);
    
    // Send an HTTP response to a socket
    void sendResponse(int clientSocket, const Response& response);
    
    // Buffer size for receiving requests
    static constexpr size_t BUFFER_SIZE = 65536;
};

#endif // HTTP_SERVER_H 