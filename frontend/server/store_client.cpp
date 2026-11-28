#include "store_client.h"
#include "utils.h"
#include <iostream>
#include <sstream>
#include <string>
#include <cstring>
#include <cstdio>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/time.h>
#include <algorithm>
#include <chrono>
#include <thread>

#ifndef STORECLIENT_DEBUG
#define STORECLIENT_DEBUG 0   // Set to 1 to enable verbose StoreClient logging
#endif

#if STORECLIENT_DEBUG
#define SC_LOG(...) printf(__VA_ARGS__)
#else
#define SC_LOG(...)
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0   // macOS: SIGPIPE is ignored process-wide instead
#endif

// Write retries. The coordinator drops a dead primary within its worker
// timeout plus one check period (about 8 s); writes to its rows cannot succeed
// until then, so retry at a steady pace instead of backing off, which would
// leave writes waiting seconds after the new primary is ready.
static const int WRITE_RETRY_MS = 200;
static const int WRITE_RETRY_BUDGET_MS = 12000;

StoreClient::StoreClient(const std::string& coordinatorHost, int coordinatorPort)
    : coordinatorHost_(coordinatorHost), coordinatorPort_(coordinatorPort) {}

StoreClient::~StoreClient() {}

bool StoreClient::init() {
    // Connections are opened per request; nothing to set up.
    return true;
}

static std::string cellQuery(const std::string& row, const std::string& col) {
    return "row=" + urlEncode(row) + "&col=" + urlEncode(col);
}

bool StoreClient::put(const std::string& row, const std::string& col, const std::string& value) {
    return write("put", row, col, "", value) == Result::OK;
}

std::string StoreClient::get(const std::string& row, const std::string& col) {
    std::string value;
    return getValue(row, col, value) == Result::OK ? value : "";
}

StoreClient::Result StoreClient::getValue(const std::string& row, const std::string& col, std::string& value) {
    const std::string target = "/get?" + cellQuery(row, col);
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::vector<std::string> replicas = getReplicasForRow(row);
        bool notFound = false;
        for (const auto& server : replicas) {
            HttpReply reply = request(server, "GET", target, "");
            if (reply.status == 200) {
                value = reply.body;
                return Result::OK;
            }
            if (reply.status == 404) {
                // The primary is authoritative; otherwise keep looking in
                // case this replica has not caught up yet.
                if (server == replicas.front()) return Result::NOT_FOUND;
                notFound = true;
                continue;
            }
            SC_LOG("get %s from %s failed (%d)\n", row.c_str(), server.c_str(), reply.status);
        }
        if (notFound) return Result::NOT_FOUND;
        forgetRow(row);
    }
    return Result::ERROR;
}

bool StoreClient::cput(const std::string& row, const std::string& col,
                     const std::string& expectedValue, const std::string& newValue) {
    // Body = expected value followed by the new value; values can be large,
    // so neither goes into the URL.
    return write("cput", row, col, "&expected_len=" + std::to_string(expectedValue.size()),
                 expectedValue + newValue) == Result::OK;
}

bool StoreClient::del(const std::string& row, const std::string& col) {
    return write("delete", row, col, "", "") == Result::OK;
}

StoreClient::Result StoreClient::write(const std::string& op, const std::string& row, const std::string& col,
                                       const std::string& extraQuery, const std::string& body) {
    const std::string target = "/" + op + "?" + cellQuery(row, col) + extraQuery;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(WRITE_RETRY_BUDGET_MS);
    for (int attempt = 0;; ++attempt) {
        if (attempt > 0) {
            if (std::chrono::steady_clock::now() >= deadline) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(WRITE_RETRY_MS));
        }
        std::vector<std::string> replicas = getReplicasForRow(row);
        if (replicas.empty()) continue;

        HttpReply reply = request(replicas.front(), "POST", target, body);
        if (reply.status == 200) return Result::OK;
        if (reply.status == 409) return Result::CONFLICT;   // CPUT value mismatch
        // Unreachable, not the primary any more, or no quorum: ask again.
        SC_LOG("%s %s on %s failed (%d): %s\n", op.c_str(), row.c_str(),
               replicas.front().c_str(), reply.status, reply.body.c_str());
        forgetRow(row);
    }
    std::cerr << "[StoreClient] " << op << " failed for row " << row << std::endl;
    return Result::ERROR;
}

// Returns the cached replica list for the row, asking the coordinator on a miss.
std::vector<std::string> StoreClient::getReplicasForRow(const std::string& row) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = replicaCache_.find(row);
        if (it != replicaCache_.end()) return it->second;
    }

    const std::string coordinator = coordinatorHost_ + ":" + std::to_string(coordinatorPort_);
    HttpReply reply = request(coordinator, "GET", "/getreplicas?row=" + urlEncode(row), "");
    if (reply.status != 200) {
        SC_LOG("getReplicasForRow: coordinator answered %d\n", reply.status);
        return {};
    }

    std::vector<std::string> replicas;
    for (const auto& line : split(reply.body, "\n")) {
        std::string addr = trim(line);
        if (!addr.empty()) replicas.push_back(addr);
    }
    if (!replicas.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        replicaCache_[row] = replicas;
    }
    return replicas;
}

void StoreClient::forgetRow(const std::string& row) {
    std::lock_guard<std::mutex> lock(mutex_);
    replicaCache_.erase(row);
}

StoreClient::HttpReply StoreClient::request(const std::string& server, const std::string& method,
                                            const std::string& target, const std::string& body) {
    std::stringstream ss;
    ss << method << " " << target << " HTTP/1.1\r\n";
    ss << "Host: " << server << "\r\n";
    if (method == "POST") {
        ss << "Content-Type: application/octet-stream\r\n";
        ss << "Content-Length: " << body.size() << "\r\n";
    }
    ss << "Connection: close\r\n";
    ss << "\r\n";
    ss << body;

    HttpReply reply;
    std::string raw = sendCommand(server, ss.str());
    size_t headerEnd = raw.find("\r\n\r\n");
    if (raw.compare(0, 5, "HTTP/") != 0 || headerEnd == std::string::npos) {
        return reply;   // status 0: transport failure
    }

    // Status line: HTTP/1.1 <code> <reason>
    size_t sp = raw.find(' ');
    try {
        reply.status = std::stoi(raw.substr(sp + 1, 3));
    } catch (...) {
        reply.status = 0;
        return reply;
    }
    reply.body = raw.substr(headerEnd + 4);
    return reply;
}

std::string StoreClient::sendCommand(const std::string& server, const std::string& command) {
    // Parse server address
    size_t colonPos = server.find(':');
    if (colonPos == std::string::npos) {
        return "ERROR Invalid server address";
    }

    std::string host = server.substr(0, colonPos);
    int port = std::stoi(server.substr(colonPos + 1));

    // Create socket
    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        return "ERROR Could not create socket";
    }

    // Resolve host (getaddrinfo is thread-safe, gethostbyname is not)
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* resolved = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &resolved) != 0 || resolved == nullptr) {
        close(sockfd);
        return "ERROR Could not resolve host";
    }

    // Set up server address
    struct sockaddr_in serverAddr;
    memcpy(&serverAddr, resolved->ai_addr, sizeof(serverAddr));
    serverAddr.sin_port = htons(port);
    freeaddrinfo(resolved);

    // Connect to server
    if (connect(sockfd, (struct sockaddr*)&serverAddr, sizeof(serverAddr)) < 0) {
        close(sockfd);
        return "ERROR Could not connect to server";
    }

    // Never block forever on a stuck peer
    {
        struct timeval tv;
        tv.tv_sec  = 10;
        tv.tv_usec = 0;
        setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }

    // Ensure the entire command is sent, even for large payloads
    size_t totalSent = 0;
    size_t cmdLen = command.size();

#if STORECLIENT_DEBUG
    // Optional: avoid dumping huge binary data to stdout
    if (cmdLen < 2048) {
        printf("sendCommand: command (%zu bytes): %s\n", cmdLen, command.c_str());
    } else {
        printf("sendCommand: command size %zu bytes (payload omitted)\n", cmdLen);
    }
#endif

    while (totalSent < cmdLen) {
        ssize_t sent = send(sockfd, command.c_str() + totalSent, cmdLen - totalSent, MSG_NOSIGNAL);
        if (sent < 0) {
            close(sockfd);
            return "ERROR Could not send command";
        }
        totalSent += static_cast<size_t>(sent);
    }

    // Read until the full body (per Content-Length) has arrived; the peer may
    // keep the connection open.
    char buffer[65536];
    std::string response;
    ssize_t bytesRead;
    ssize_t contentLength = -1;           // -1 => unknown yet, >=0 => total body bytes expected
    size_t headerEndPos   = std::string::npos;

    while ((bytesRead = recv(sockfd, buffer, sizeof(buffer), 0)) > 0) {
        response.append(buffer, static_cast<size_t>(bytesRead));

        if (headerEndPos == std::string::npos) {
            headerEndPos = response.find("\r\n\r\n");
            if (headerEndPos != std::string::npos) {
                std::istringstream hs(response.substr(0, headerEndPos));
                std::string line;
                while (std::getline(hs, line)) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (toLower(line).rfind("content-length:", 0) == 0) {
                        try {
                            contentLength = std::stoll(trim(line.substr(15)));
                        } catch (...) {
                            contentLength = 0;
                        }
                        break;
                    }
                }
                if (contentLength == -1) contentLength = 0;
            }
        }

        if (headerEndPos != std::string::npos &&
            response.size() >= headerEndPos + 4 + static_cast<size_t>(contentLength)) {
            break; // full message received
        }
    }

    close(sockfd);
    return response;
}
