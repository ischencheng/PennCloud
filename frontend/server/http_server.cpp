#include "http_server.h"
#include "constants.h"
#include "utils.h"
#include <iostream>
#include <sstream>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/select.h>
#include <thread>
#include <chrono>
#include <algorithm>
#include <csignal>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0   // macOS: SIGPIPE is ignored in start()
#endif

HttpServer::HttpServer(int port, const std::string& coordinatorHost, int coordinatorPort)
    : port_(port),
      serverSocket_(-1),
      running_(false),
      coordinatorHost_(coordinatorHost),
      coordinatorPort_(coordinatorPort),
      storeClient_(new StoreClient(coordinatorHost, coordinatorPort)),
      activeConnections_(0),
      totalRequests_(0) {
        std::cerr << coordinatorPort_ << std::endl;
      }

HttpServer::~HttpServer() {
    stop();
    delete storeClient_;
}

bool HttpServer::start() {
    // A client hanging up mid-response must not kill the process.
    signal(SIGPIPE, SIG_IGN);

    // Initialize store client
    if (!storeClient_->init()) {
        std::cerr << "Failed to initialize store client" << std::endl;
        return false;
    }
    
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
    acceptThread_ = std::thread(&HttpServer::acceptConnections, this);
    
    std::cout << "Server started on port " << port_ << std::endl;
    
    return true;
}

void HttpServer::stop() {
    if (running_) {
        running_ = false;
        
        // Close server socket to break the accept loop
        if (serverSocket_ >= 0) {
            close(serverSocket_);
            serverSocket_ = -1;
        }
        
        // Connect to the server to unblock accept()
        int sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock >= 0) {
            struct sockaddr_in addr;
            addr.sin_family = AF_INET;
            addr.sin_port = htons(port_);
            addr.sin_addr.s_addr = inet_addr("127.0.0.1");
            connect(sock, (struct sockaddr*)&addr, sizeof(addr));
            close(sock);
        }
        
        // Wait for accept thread to finish
        if (acceptThread_.joinable()) {
            acceptThread_.join();
        }
        
        // Wait for worker threads to finish
        for (auto& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        
        workers_.clear();
        
        std::cout << "Server stopped" << std::endl;
    }
}

void HttpServer::registerHandler(const std::string& path, const RequestHandler& handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    handlers_[path] = handler;
}

void HttpServer::setStoreClient(StoreClient* client) {
    // Store the pointer instead of copying the object
    storeClient_ = client;
}

HttpServer::ServerStatus HttpServer::getStatus() const {
    ServerStatus status;
    status.activeConnections = activeConnections_.load();
    status.totalRequests = totalRequests_.load();
    
    // These would require OS-specific code to implement properly
    status.cpuUsage = 0.0;
    status.memoryUsage = 0.0;
    
    return status;
}

int HttpServer::getPort() const {
    return port_;
}

std::string HttpServer::getHost() const {
    return getLocalIpAddress();
}

RequestHandler HttpServer::findHandler(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    // First, try exact match
    auto it = handlers_.find(path);
    if (it != handlers_.end()) {
        return it->second;
    }
    
    // Try to find a wildcard handler that matches the beginning of the path
    size_t lastSlash = path.find_last_of('/');
    if (lastSlash != std::string::npos) {
        std::string parentPath = path.substr(0, lastSlash + 1) + "*";
        it = handlers_.find(parentPath);
        if (it != handlers_.end()) {
            return it->second;
        }
    }
    
    // Default handler
    it = handlers_.find("*");
    if (it != handlers_.end()) {
        return it->second;
    }
    
    // No handler found, return a function that returns 404
    return [](const Request& req, Response& res, StoreClient& store) {
        res = Response::notFound();
    };
}

void HttpServer::acceptConnections() {
    while (running_) {
        struct sockaddr_in clientAddr;
        socklen_t clientAddrLen = sizeof(clientAddr);
        
        // Accept a new connection
        int clientSocket = accept(serverSocket_, (struct sockaddr*)&clientAddr, &clientAddrLen);
        
        if (clientSocket < 0) {
            // Check if server is shutting down
            if (!running_) {
                break;
            }
            
            std::cerr << "Failed to accept connection" << std::endl;
            continue;
        }
        
        // Create a new thread to handle the client
        std::thread clientThread(&HttpServer::handleClient, this, clientSocket);
        
        // Detach the thread so it runs independently
        clientThread.detach();
        
        // Add to worker threads
        std::lock_guard<std::mutex> lock(mutex_);
        workers_.push_back(std::move(clientThread));
        
        // Clean up completed threads
        workers_.erase(
            std::remove_if(workers_.begin(), workers_.end(),
                          [](const std::thread& t) { return !t.joinable(); }),
            workers_.end());
    }
}

void HttpServer::handleClient(int clientSocket) {
    // Increment active connection count
    activeConnections_++;
    
    // Ensure socket is closed when this function returns
    std::shared_ptr<void> socketGuard(nullptr, [clientSocket](void*) { close(clientSocket); });

    const int KEEP_ALIVE_TIMEOUT_SEC = 30; // idle timeout for persistent connections
    const int MAX_KEEP_ALIVE_REQ     = 100; // max requests per connection

    int handledReq = 0;
    bool keepAlive = true;  // assume keep-alive by default for HTTP/1.1
    std::string pending;    // bytes received past the previous request

    // A stalled sender must not pin this thread forever.
    struct timeval ioTimeout;
    ioTimeout.tv_sec = KEEP_ALIVE_TIMEOUT_SEC;
    ioTimeout.tv_usec = 0;
    setsockopt(clientSocket, SOL_SOCKET, SO_RCVTIMEO, &ioTimeout, sizeof(ioTimeout));

    while (running_ && keepAlive) {
        // 1. Wait for data to arrive with timeout so we can close idle connections
        if (pending.empty()) {
            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(clientSocket, &readSet);
            struct timeval tv;
            tv.tv_sec  = KEEP_ALIVE_TIMEOUT_SEC;
            tv.tv_usec = 0;
            int ready  = select(clientSocket + 1, &readSet, nullptr, nullptr, &tv);
            if (ready <= 0) {
                // timeout or error -> close connection
                break;
            }
        }

        // 2. Read a full HTTP request
        std::string requestData;
        ReadResult read = readFullRequest(clientSocket, pending, requestData);
        if (read == ReadResult::CLOSED) break;
        if (read != ReadResult::OK) {
            Response errResp;
            errResp.setStatus(read == ReadResult::TOO_LARGE ? http::PAYLOAD_TOO_LARGE : http::BAD_REQUEST);
            errResp.setContentType(CONTENT_TYPE_TEXT);
            errResp.setBody(read == ReadResult::TOO_LARGE ? "Request too large" : "Malformed request");
            errResp.addHeader("Connection", "close");
            sendResponse(clientSocket, errResp);
            break;
        }

        // 3. Parse request
        Request request;
        bool parsed = false;
        try {
            parsed = request.parse(requestData);
        } catch (const std::exception& e) {
            parsed = false;
        }
        if (!parsed) {
            Response errResp = Response::badRequest("Malformed request");
            errResp.addHeader("Connection", "close");
            sendResponse(clientSocket, errResp);
            break;
        }

        totalRequests_++;

        // Handle preflight OPTIONS requests for CORS
        if (request.getMethod() == Request::UNKNOWN && request.getHeader("Access-Control-Request-Method") != "") {
            Response preResp;
            preResp.setStatus(http::OK);
            preResp.addHeader("Access-Control-Allow-Origin", "*");
            preResp.addHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
            preResp.addHeader("Access-Control-Allow-Headers", "Content-Type");
            preResp.addHeader("Connection", "close");
            sendResponse(clientSocket, preResp);
            break;
        }

        // 4. Find handler & build response
        Response response;
        try {
            auto handler = findHandler(request.getPath());
            handler(request, response, *storeClient_);
        } catch (const std::exception& e) {
            std::cerr << "Handler exception: " << e.what() << std::endl;
            response = Response::internalError(e.what());
        }

        // Always add CORS headers
        response.addHeader("Access-Control-Allow-Origin", "*");
        response.addHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
        response.addHeader("Access-Control-Allow-Headers", "Content-Type");

        // 5. Determine if we should keep the connection alive
        std::string connHdr = toLower(request.getHeader("Connection"));
        if (request.getVersion() == "HTTP/1.1") {
            // HTTP/1.1 defaults to keep-alive unless "close" specified
            keepAlive = (connHdr != "close");
        } else { // HTTP/1.0
            keepAlive = (connHdr == "keep-alive");
        }

        // also enforce max requests per connection
        handledReq++;
        if (handledReq >= MAX_KEEP_ALIVE_REQ) {
            keepAlive = false;
        }

        if (keepAlive) {
            response.addHeader("Connection", "keep-alive");
            std::stringstream ka;
            ka << "timeout=" << KEEP_ALIVE_TIMEOUT_SEC << ", max=" << (MAX_KEEP_ALIVE_REQ - handledReq);
            response.addHeader("Keep-Alive", ka.str());
        } else {
            response.addHeader("Connection", "close");
        }

        // 6. Send response
        sendResponse(clientSocket, response);

        if (!keepAlive) {
            // we are going to close
            break;
        }
    }

    // Decrement active connection count
    activeConnections_--;
}

void HttpServer::sendResponse(int clientSocket, const Response& response) {
    auto start = std::chrono::high_resolution_clock::now();
    
    // Get response as string
    std::string responseStr = response.toString();
    
    // Send response
    ssize_t totalSent = 0;
    while (static_cast<size_t>(totalSent) < responseStr.size()) {
        ssize_t sent = send(clientSocket, responseStr.c_str() + totalSent, 
                          responseStr.size() - totalSent, MSG_NOSIGNAL);
        
        if (sent < 0) {
            // Error sending data
            std::cerr << "Error sending response: " << strerror(errno) << std::endl;
            break;
        }
        
        totalSent += sent;
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    std::chrono::duration<double, std::milli> elapsed = end - start;
    if (elapsed.count() > 1000) {
        std::cout << "Slow response: " << elapsed.count() << "ms" << std::endl;
    }
} 

// Reads exactly one HTTP request (headers plus Content-Length body).
HttpServer::ReadResult HttpServer::readFullRequest(int clientSocket, std::string& pending, std::string& rawReq) {
    std::string data;
    data.swap(pending);
    size_t headerEnd = data.find("\r\n\r\n");
    size_t contentLen = 0;
    bool haveLength = false;
    char buf[BUFFER_SIZE];

    while (true) {
        if (headerEnd == std::string::npos) {
            headerEnd = data.find("\r\n\r\n");
            if (headerEnd == std::string::npos && data.size() > MAX_HEADER_SIZE) {
                return ReadResult::TOO_LARGE;
            }
        }
        if (headerEnd != std::string::npos && !haveLength) {
            std::istringstream iss(data.substr(0, headerEnd + 2));
            std::string line;
            while (std::getline(iss, line)) {
                if (toLower(line).rfind("content-length:", 0) == 0) {
                    try {
                        contentLen = std::stoull(trim(line.substr(15)));
                    } catch (...) {
                        return ReadResult::BAD_REQUEST;
                    }
                    break;
                }
            }
            if (contentLen > MAX_UPLOAD_SIZE + MAX_HEADER_SIZE) return ReadResult::TOO_LARGE;
            haveLength = true;
        }
        if (haveLength) {
            size_t need = headerEnd + 4 + contentLen;   // 4 => "\r\n\r\n"
            if (data.size() >= need) {
                pending = data.substr(need);
                data.resize(need);
                rawReq.swap(data);
                return ReadResult::OK;
            }
        }

        ssize_t n = recv(clientSocket, buf, sizeof(buf), 0);
        if (n <= 0) return ReadResult::CLOSED;   // closed, error or timeout
        data.append(buf, n);
    }
}
