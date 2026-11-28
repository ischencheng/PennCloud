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
#include <iostream>
#include <sstream>

#define MAX_COMMAND_SIZE 1024

std::string get_current_time() {
    time_t rawtime;
    struct tm *timeinfo;
    char buffer[80];

    time(&rawtime);
    timeinfo = localtime(&rawtime);
    strftime(buffer, sizeof(buffer), "%a %b %d %H:%M:%S %Y", timeinfo);
    
    return std::string(buffer);
}

bool is_valid_email(const std::string &email, std::string &user) {
    const std::regex pattern(R"([a-zA-Z0-9._%+-]+@[a-zA-Z0-9.-]+)");

    //std::cout << email << std::endl;
    if (email.front() == '<' && email.back() == '>') {
        user = email.substr(1, email.size() - 2);
    } else {
        return false;
    }
    if (std::regex_match(user, pattern)) {
        return true;
    }
    return false;
}

void computeDigest(char *data, int dataLengthBytes, unsigned char *digestBuffer)
{
    /* The digest will be written to digestBuffer, which must be at least MD5_DIGEST_LENGTH bytes long */

    MD5_CTX c;
    MD5_Init(&c);
    MD5_Update(&c, data, dataLengthBytes);
    MD5_Final(digestBuffer, &c);
}

std::string compute_md5_hex(const std::string &data) {
    unsigned char digest[MD5_DIGEST_LENGTH];
    computeDigest((char *)data.c_str(), data.size(), digest);

    std::ostringstream oss;
    for (int i = 0; i < MD5_DIGEST_LENGTH; ++i) {
        oss << std::hex << std::setw(2) << std::setfill('0') << (int)digest[i];
    }
    return oss.str();
}
