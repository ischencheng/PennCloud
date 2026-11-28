#ifndef WEBMAIL_UTILS_H
#define WEBMAIL_UTILS_H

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
#include <openssl/md5.h>
#include <iomanip>
#include <vector>

struct ClientArgs {
    int client_fd;
    int server_fd;
    std::string master_host;
    int master_port; // KVS coordinator
    bool trusted;    // peer is on this machine (the frontend); may relay

    ClientArgs(int client, int server, std::string host, int port, bool trusted_peer = false)
        : client_fd(client), server_fd(server), master_host(host), master_port(port), trusted(trusted_peer) {}
};

std::string get_current_time();
bool is_valid_email(const std::string &email, std::string &user);
void computeDigest(char *data, int dataLengthBytes, unsigned char *digestBuffer);
std::string compute_md5_hex(const std::string &data);



#endif