#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/file.h>
#include <map>
#include <set>
#include <string>
#include <regex>
#include <ctime>
#include <signal.h>
#include <csignal>
#include <iostream>
#include <cerrno>
#include <memory>
#include <thread>
#include "smtp_worker.h"
#include "utils.h"
#include "../frontend/server/store_client.h"
#include "../frontend/server/http_server.h"
#include "../frontend/server/constants.h"
#include "../frontend/server/response.h"
#include "../frontend/server/request.h"
#include "../frontend/server/utils.h"

#define DEFAULT_SMTP_PORT 2500
#define BUFFER_SIZE 2048
#define MAX_CLIENTS 1000
#define MASTER_PORT 9000
#define MAX_EMAIL_SIZE (50 * 1024 * 1024)  // 50MB

int server_fd;
bool debug_mode=false;

void parseCoordinatorAddress(const std::string& address, std::string& host, int& port);

int main(int argc, char *argv[]) {
    int smtp_port = DEFAULT_SMTP_PORT;
    int master_port = MASTER_PORT;
    std::string master_host = "localhost";
    int opt;
    while ((opt = getopt(argc, argv, "d:p:c:av")) != -1) {
        switch (opt) {
            case 'p':
                smtp_port = atoi(optarg);
                break;
            case 'c': {
                std::string address = optarg;
                parseCoordinatorAddress(address, master_host, master_port);
                break;
            }
            case 'a':
                fprintf(stderr, "PennCloud SMTP server\n");
                return 0;
            case 'v':
            debug_mode = true;
            break;
            default:
                fprintf(stderr, "Usage: %s [-p port] [-c kvs coordinator host:port] [-a] [-v]\n", argv[0]);
                return 1;
        }
    }
    // A client hanging up mid-reply must not kill the server.
    signal(SIGPIPE, SIG_IGN);

    //init smtp server
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int reuse = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct sockaddr_in servaddr;
    bzero(&servaddr, sizeof(servaddr));
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = INADDR_ANY;
    servaddr.sin_port = htons(smtp_port);
    if (bind(server_fd, (struct sockaddr *)&servaddr, sizeof(servaddr)) < 0 ||
        listen(server_fd, MAX_CLIENTS) < 0) {
        perror("SMTP server cannot listen");
        return 1;
    }

    if (debug_mode) std::cerr << "SMTP server listening on port " << smtp_port << std::endl;

    // StoreClient is thread-safe; all sessions share one replica cache.
    auto store_client = std::make_shared<StoreClient>(master_host, master_port);

    while (1) {
        struct sockaddr_in clientaddr;
        socklen_t clientaddrlen = sizeof(clientaddr);
        int client_fd = accept(server_fd, (struct sockaddr*)&clientaddr, &clientaddrlen);
        if (client_fd < 0) {
            if (errno != EINTR) perror("accept");
            continue;
        }

        if (debug_mode) fprintf(stderr, "[%d] New connection\n", client_fd);

        bool trusted = (ntohl(clientaddr.sin_addr.s_addr) >> 24) == 127;
        ClientArgs client_args(client_fd, server_fd, master_host, master_port, trusted);
        std::thread([client_args, store_client]() {
            SmtpWorker worker(client_args, store_client);
            worker.run();
            close(client_args.client_fd);
        }).detach();
    }
    return 0;
}

// Parse coordinator address from HTTP
void parseCoordinatorAddress(const std::string& address, std::string& host, int& port) {
    size_t colonPos = address.find(':');
    if (colonPos == std::string::npos) {
        host = address;
        port = 9000;  // Default port
    } else {
        host = address.substr(0, colonPos);
        try {
            port = std::stoi(address.substr(colonPos + 1));
        } catch (...) {
            port = 9000;  // Default port
        }
    }
}
