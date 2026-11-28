#ifndef UTIL_H
#define UTIL_H

#include <iostream>
#include <string>
#include <thread>
#include <chrono>
#include <sstream>
#include <curl/curl.h>
#include <boost/filesystem.hpp>
#include <fstream>
#include <getopt.h>
#include <random>
#include <unordered_map>
#include <mutex>
#include <grpcpp/grpcpp.h>
#include <sys/types.h>
#include <sys/fcntl.h>

static std::string generateRandomId() {
    std::random_device rd;
    std::mt19937 gen(rd());
    // integer between 0-25
    std::uniform_int_distribution<> dis(0, 25);

    std::string id;
    id.reserve(5); // 5 charactor
    for (int i = 0; i < 5; i++) {
        id.push_back(static_cast<char>('a' + dis(gen)));
    }
    return id;
}

static std::string toHex(const std::string& data) {
    static const char* hex_digits = "0123456789ABCDEF";
    std::string out;
    out.reserve(data.size() * 2);
    for (unsigned char c : data) {
        out.push_back(hex_digits[c >> 4]);
        out.push_back(hex_digits[c & 0x0F]);
    }
    return out;
}

static std::string fromHex(const std::string& hex) {
    if (hex.size() % 2 != 0) return "";
    std::string out;
    out.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        unsigned char high = std::isdigit(hex[i]) ? hex[i] - '0' : std::toupper(hex[i]) - 'A' + 10;
        unsigned char low  = std::isdigit(hex[i+1]) ? hex[i+1] - '0' : std::toupper(hex[i+1]) - 'A' + 10;
        out.push_back(static_cast<char>((high << 4) | low));
    }
    return out;
}

inline void fsyncFile(const std::string& path) {
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd != -1) {
        ::fsync(fd);
        ::close(fd);
    }
}

inline int getGRPCPort(const std::string& port) {
    return std::stoi(port) + 100;
}

inline std::string escapeHtml(const std::string& s){
    std::string r; r.reserve(s.size());
    for(char c: s){
        switch(c){
            case '&': r.append("&amp;");  break;
            case '<': r.append("&lt;");   break;
            case '>': r.append("&gt;");   break;
            case '"': r.append("&quot;"); break;
            case '\'':r.append("&#39;");  break;
            default : r.push_back(c);
        }
    }
    return r;
}

inline std::string formatTimestamp(long long timestamp) {
    time_t seconds = timestamp / 1000;
    struct tm timeinfo;
    char buffer[80];
    
    localtime_r(&seconds, &timeinfo);
    strftime(buffer, sizeof(buffer), "%H:%M:%S", &timeinfo);
    
    int ms = timestamp % 1000;
    char result[100];
    snprintf(result, sizeof(result), "%s.%03d", buffer, ms);
    
    return std::string(result);
}

#endif