#include "utils.h"
#include "constants.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <regex>
#include <openssl/md5.h>

// String manipulation functions
std::string trim(const std::string& str) {
    auto start = std::find_if_not(str.begin(), str.end(), [](unsigned char c) {
        return std::isspace(c);
    });
    auto end = std::find_if_not(str.rbegin(), str.rend(), [](unsigned char c) {
        return std::isspace(c);
    }).base();
    
    return (start < end) ? std::string(start, end) : std::string();
}

std::vector<std::string> split(const std::string& str, const std::string& delimiter) {
    std::vector<std::string> tokens;
    size_t start = 0;
    size_t end = str.find(delimiter);
    
    while (end != std::string::npos) {
        tokens.push_back(str.substr(start, end - start));
        start = end + delimiter.length();
        end = str.find(delimiter, start);
    }
    
    tokens.push_back(str.substr(start));
    return tokens;
}

std::string toLower(const std::string& str) {
    std::string result = str;
    std::transform(result.begin(), result.end(), result.begin(), 
                   [](unsigned char c){ return std::tolower(c); });
    return result;
}

std::string toUpper(const std::string& str) {
    std::string result = str;
    std::transform(result.begin(), result.end(), result.begin(), 
                   [](unsigned char c){ return std::toupper(c); });
    return result;
}

std::string urlDecode(const std::string& str) {
    std::string result;
    
    for (size_t i = 0; i < str.length(); i++) {
        if (str[i] == '%' && i + 2 < str.length()) {
            int value;
            std::istringstream is(str.substr(i + 1, 2));
            if (is >> std::hex >> value) {
                result += static_cast<char>(value);
                i += 2;
            } else {
                result += str[i];
            }
        } else if (str[i] == '+') {
            result += ' ';
        } else {
            result += str[i];
        }
    }
    
    return result;
}

std::string urlEncode(const std::string& str) {
    std::ostringstream escaped;
    escaped.fill('0');
    escaped << std::hex;

    for (auto c : str) {
        // Keep alphanumeric and other accepted characters intact
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            escaped << c;
            continue;
        }

        // Any other characters are percent-encoded
        escaped << std::uppercase;
        escaped << '%' << std::setw(2) << int((unsigned char)c);
        escaped << std::nouppercase;
    }

    return escaped.str();
}

static const std::string base64_chars = 
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "abcdefghijklmnopqrstuvwxyz"
    "0123456789+/";

std::string base64Encode(const std::string& str) {
    std::string ret;
    int i = 0;
    int j = 0;
    unsigned char char_array_3[3];
    unsigned char char_array_4[4];
    
    for (char c : str) {
        char_array_3[i++] = c;
        if (i == 3) {
            char_array_4[0] = (char_array_3[0] & 0xfc) >> 2;
            char_array_4[1] = ((char_array_3[0] & 0x03) << 4) + ((char_array_3[1] & 0xf0) >> 4);
            char_array_4[2] = ((char_array_3[1] & 0x0f) << 2) + ((char_array_3[2] & 0xc0) >> 6);
            char_array_4[3] = char_array_3[2] & 0x3f;
            
            for (i = 0; i < 4; i++) {
                ret += base64_chars[char_array_4[i]];
            }
            i = 0;
        }
    }
    
    if (i > 0) {
        for (j = i; j < 3; j++) {
            char_array_3[j] = '\0';
        }
        
        char_array_4[0] = (char_array_3[0] & 0xfc) >> 2;
        char_array_4[1] = ((char_array_3[0] & 0x03) << 4) + ((char_array_3[1] & 0xf0) >> 4);
        char_array_4[2] = ((char_array_3[1] & 0x0f) << 2) + ((char_array_3[2] & 0xc0) >> 6);
        
        for (j = 0; j < i + 1; j++) {
            ret += base64_chars[char_array_4[j]];
        }
        
        while (i++ < 3) {
            ret += '=';
        }
    }
    
    return ret;
}

std::string base64Decode(const std::string& str) {
    int in_len = str.size();
    int i = 0;
    int j = 0;
    int in_ = 0;
    unsigned char char_array_4[4], char_array_3[3];
    std::string ret;
    
    auto is_base64 = [](unsigned char c) {
        return (std::isalnum(c) || (c == '+') || (c == '/'));
    };
    
    while (in_len-- && (str[in_] != '=') && is_base64(str[in_])) {
        char_array_4[i++] = str[in_]; in_++;
        if (i == 4) {
            for (i = 0; i < 4; i++) {
                char_array_4[i] = base64_chars.find(char_array_4[i]);
            }
            
            char_array_3[0] = (char_array_4[0] << 2) + ((char_array_4[1] & 0x30) >> 4);
            char_array_3[1] = ((char_array_4[1] & 0xf) << 4) + ((char_array_4[2] & 0x3c) >> 2);
            char_array_3[2] = ((char_array_4[2] & 0x3) << 6) + char_array_4[3];
            
            for (i = 0; i < 3; i++) {
                ret += char_array_3[i];
            }
            i = 0;
        }
    }
    
    if (i) {
        for (j = i; j < 4; j++) {
            char_array_4[j] = 0;
        }
        
        for (j = 0; j < 4; j++) {
            char_array_4[j] = base64_chars.find(char_array_4[j]);
        }
        
        char_array_3[0] = (char_array_4[0] << 2) + ((char_array_4[1] & 0x30) >> 4);
        char_array_3[1] = ((char_array_4[1] & 0xf) << 4) + ((char_array_4[2] & 0x3c) >> 2);
        char_array_3[2] = ((char_array_4[2] & 0x3) << 6) + char_array_4[3];
        
        for (j = 0; j < i - 1; j++) {
            ret += char_array_3[j];
        }
    }
    
    return ret;
}

std::string generateRandomId(size_t length) {
    static const char alphanum[] =
        "0123456789"
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
        "abcdefghijklmnopqrstuvwxyz";
    
    std::random_device rd;
    std::mt19937 generator(rd());
    std::uniform_int_distribution<int> distribution(0, sizeof(alphanum) - 2);
    
    std::string id;
    id.reserve(length);
    for (size_t i = 0; i < length; ++i) {
        id += alphanum[distribution(generator)];
    }
    
    return id;
}

// File functions
std::string getFileExtension(const std::string& filename) {
    size_t dotPos = filename.find_last_of('.');
    return (dotPos == std::string::npos) ? "" : filename.substr(dotPos);
}

bool fileExists(const std::string& path) {
    std::ifstream file(path);
    return file.good();
}

std::string readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return "";
    }
    
    std::string content((std::istreambuf_iterator<char>(file)),
                        std::istreambuf_iterator<char>());
    return content;
}

bool writeFile(const std::string& path, const std::string& content) {
    std::ofstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    
    file << content;
    return file.good();
}

std::string getMimeType(const std::string& filename) {
    std::string ext = getFileExtension(filename);
    ext = toLower(ext);
    
    auto it = MIME_TYPES.find(ext);
    if (it != MIME_TYPES.end()) {
        return it->second;
    }
    
    return CONTENT_TYPE_OCTET;
}

// HTTP related functions
std::unordered_map<std::string, std::string> parseQueryString(const std::string& query) {
    std::unordered_map<std::string, std::string> params;
    std::vector<std::string> pairs = split(query, "&");
    
    for (const auto& pair : pairs) {
        size_t equalsPos = pair.find('=');
        if (equalsPos != std::string::npos) {
            std::string key = urlDecode(pair.substr(0, equalsPos));
            std::string value = urlDecode(pair.substr(equalsPos + 1));
            params[key] = value;
        }
    }
    
    return params;
}

std::unordered_map<std::string, std::string> parseFormData(const std::string& body) {
    return parseQueryString(body);
}

std::unordered_map<std::string, std::string> parseCookies(const std::string& cookieHeader) {
    std::unordered_map<std::string, std::string> cookies;
    std::vector<std::string> cookiePairs = split(cookieHeader, "; ");
    
    for (const auto& pair : cookiePairs) {
        size_t equalsPos = pair.find('=');
        if (equalsPos != std::string::npos) {
            std::string key = pair.substr(0, equalsPos);
            std::string value = pair.substr(equalsPos + 1);
            cookies[key] = value;
        }
    }
    
    return cookies;
}

// Date/time functions
std::string getCurrentTime() {
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    return formatTime(time);
}

std::string formatTime(time_t time) {
    char buffer[100];
    struct tm* timeinfo = gmtime(&time);
    
    // Format: Wed, 21 Oct 2015 07:28:00 GMT
    strftime(buffer, sizeof(buffer), "%a, %d %b %Y %H:%M:%S GMT", timeinfo);
    
    return std::string(buffer);
}

// Template functions
// Replaces $name and {{name}} placeholders in a single pass over the
// template, so substituted values are never scanned again and $foo never
// matches inside $foo_bar.
std::string renderTemplate(const std::string& templateStr, 
                         const std::unordered_map<std::string, std::string>& variables) {
    auto isIdent = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    std::string result;
    result.reserve(templateStr.size());

    size_t i = 0;
    while (i < templateStr.size()) {
        if (templateStr[i] == '$') {
            size_t j = i + 1;
            while (j < templateStr.size() && isIdent(templateStr[j])) ++j;
            auto it = variables.find(templateStr.substr(i + 1, j - i - 1));
            if (j > i + 1 && it != variables.end()) {
                result += it->second;
                i = j;
                continue;
            }
        } else if (templateStr.compare(i, 2, "{{") == 0) {
            size_t close = templateStr.find("}}", i + 2);
            if (close != std::string::npos) {
                auto it = variables.find(templateStr.substr(i + 2, close - i - 2));
                if (it != variables.end()) {
                    result += it->second;
                    i = close + 2;
                    continue;
                }
            }
        }
        result += templateStr[i++];
    }
    return result;
}

std::string htmlEscape(const std::string& str) {
    std::string out;
    out.reserve(str.size());
    for (char c : str) {
        switch (c) {
            case '&':  out += "&amp;";  break;
            case '<':  out += "&lt;";   break;
            case '>':  out += "&gt;";   break;
            case '"':  out += "&quot;"; break;
            case '\'': out += "&#39;";  break;
            default:   out += c;
        }
    }
    return out;
}

// Networking functions
bool isPortAvailable(int port) {
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        return false;
    }
    
    sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);
    
    int optval = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval));
    
    bool available = (bind(sock, (struct sockaddr*)&addr, sizeof(addr)) == 0);
    
    close(sock);
    return available;
}

std::string getLocalIpAddress() {
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        return "127.0.0.1";
    }
    
    sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("8.8.8.8");  // Google's DNS server
    addr.sin_port = htons(53);  // DNS port
    
    if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(sock);
        return "127.0.0.1";
    }
    
    sockaddr_in localAddr;
    socklen_t addrLen = sizeof(localAddr);
    if (getsockname(sock, (struct sockaddr*)&localAddr, &addrLen) < 0) {
        close(sock);
        return "127.0.0.1";
    }
    
    close(sock);
    return inet_ntoa(localAddr.sin_addr);
}

// Chunked transfer encoding functions
std::vector<std::string> encodeChunked(const std::string& content, size_t chunkSize) {
    std::vector<std::string> chunks;
    size_t pos = 0;
    
    while (pos < content.length()) {
        size_t remaining = content.length() - pos;
        size_t size = std::min(chunkSize, remaining);
        
        std::stringstream ss;
        ss << std::hex << size << "\r\n";
        ss << content.substr(pos, size) << "\r\n";
        
        chunks.push_back(ss.str());
        pos += size;
    }
    
    // Add final chunk
    chunks.push_back("0\r\n\r\n");
    
    return chunks;
}

std::string decodeChunked(const std::string& chunkedContent) {
    std::string result;
    size_t pos = 0;
    
    while (pos < chunkedContent.length()) {
        // Find the end of the chunk size line
        size_t sizeEnd = chunkedContent.find("\r\n", pos);
        if (sizeEnd == std::string::npos) {
            break;
        }
        
        // Parse the chunk size
        std::string sizeStr = chunkedContent.substr(pos, sizeEnd - pos);
        size_t size;
        std::istringstream(sizeStr) >> std::hex >> size;
        
        // If chunk size is 0, we're done
        if (size == 0) {
            break;
        }
        
        // Extract the chunk content
        size_t contentStart = sizeEnd + 2;
        size_t contentEnd = contentStart + size;
        
        if (contentEnd + 2 > chunkedContent.length()) {
            break;
        }
        
        result += chunkedContent.substr(contentStart, size);
        
        // Move to the next chunk
        pos = contentEnd + 2;
    }
    
    return result;
}

std::string formatFileSize(const std::string& sizeStr) {
    if (sizeStr.empty()) {
        return "0 B";
    }
    
    try {
        long size = std::stol(sizeStr);
        const char* units[] = {"B", "KB", "MB", "GB", "TB"};
        int unitIndex = 0;
        double fileSize = static_cast<double>(size);
        
        while (fileSize >= 1024.0 && unitIndex < 4) {
            fileSize /= 1024.0;
            unitIndex++;
        }
        
        std::ostringstream ss;
        ss << std::fixed << std::setprecision(unitIndex > 0 ? 1 : 0) << fileSize << " " << units[unitIndex];
        return ss.str();
    } catch (std::exception& e) {
        return "0 B";
    }
}

std::string getCurrentTimeStr() {
    auto now = std::chrono::system_clock::now();
    std::time_t time = std::chrono::system_clock::to_time_t(now);
    std::string timeStr = std::ctime(&time);
    
    // Remove newline at the end if present
    if (!timeStr.empty() && timeStr[timeStr.size() - 1] == '\n') {
        timeStr.erase(timeStr.size() - 1);
    }
    
    return timeStr;
} 

// RZ: email utils
std::vector<std::string> split_hash(const std::string& s, char delimiter) {
    std::vector<std::string> tokens;
    std::stringstream ss(s);
    std::string token;
    while (std::getline(ss, token, delimiter)) {
        if (!token.empty()) {
            tokens.push_back(token);
        }
    }
    return tokens;
}

std::string join_hash(const std::vector<std::string>& items, char delimiter) {
    std::ostringstream oss;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) oss << delimiter;
        oss << items[i];
    }
    return oss.str();
}

// Escape for a JSON string literal. Bytes >= 0x80 are copied as-is, so
// UTF-8 text stays intact.
std::string escape_json(const std::string& input) {
    std::ostringstream ss;
    for (unsigned char c : input) {
        switch (c) {
            case '"':  ss << "\\\""; break;
            case '\\': ss << "\\\\"; break;
            case '\n': ss << "\\n";  break;
            case '\r': ss << "\\r";  break;
            case '\t': ss << "\\t";  break;
            default:
                if (c < 0x20 || c == 0x7f) {
                    ss << "\\u" << std::hex << std::setw(4) << std::setfill('0') << (int)c << std::dec;
                } else {
                    ss << c;
                }
        }
    }
    return ss.str();
}

namespace {

void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

void skipSpace(const std::string& s, size_t& i) {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
}

bool readHex4(const std::string& s, size_t i, unsigned& value) {
    if (i + 4 > s.size()) return false;
    value = 0;
    for (size_t k = i; k < i + 4; ++k) {
        char c = s[k];
        value <<= 4;
        if (c >= '0' && c <= '9') value |= c - '0';
        else if (c >= 'a' && c <= 'f') value |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') value |= c - 'A' + 10;
        else return false;
    }
    return true;
}

// s[i] must be '"'. Leaves i after the closing quote.
bool parseJsonString(const std::string& s, size_t& i, std::string& out) {
    out.clear();
    ++i;
    while (i < s.size()) {
        char c = s[i++];
        if (c == '"') return true;
        if (c != '\\') {
            out += c;
            continue;
        }
        if (i >= s.size()) return false;
        char e = s[i++];
        switch (e) {
            case '"': case '\\': case '/': out += e; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                unsigned cp;
                if (!readHex4(s, i, cp)) return false;
                i += 4;
                // Surrogate pair
                unsigned low;
                if (cp >= 0xD800 && cp <= 0xDBFF && s.compare(i, 2, "\\u") == 0 &&
                    readHex4(s, i + 2, low) && low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    i += 6;
                }
                appendUtf8(out, cp);
                break;
            }
            default: return false;
        }
    }
    return false;
}

// Skips any JSON value starting at s[i].
bool skipJsonValue(const std::string& s, size_t& i) {
    skipSpace(s, i);
    if (i >= s.size()) return false;
    if (s[i] == '"') {
        std::string ignored;
        return parseJsonString(s, i, ignored);
    }
    if (s[i] == '{' || s[i] == '[') {
        char close = s[i] == '{' ? '}' : ']';
        ++i;
        skipSpace(s, i);
        if (i < s.size() && s[i] == close) { ++i; return true; }
        while (i < s.size()) {
            if (close == '}') {
                std::string key;
                skipSpace(s, i);
                if (i >= s.size() || s[i] != '"' || !parseJsonString(s, i, key)) return false;
                skipSpace(s, i);
                if (i >= s.size() || s[i++] != ':') return false;
            }
            if (!skipJsonValue(s, i)) return false;
            skipSpace(s, i);
            if (i < s.size() && s[i] == ',') { ++i; continue; }
            if (i < s.size() && s[i] == close) { ++i; return true; }
            return false;
        }
        return false;
    }
    // number, true, false, null
    while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' &&
           !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return true;
}

}  // namespace

std::string json_get_string(const std::string& body, const std::string& key) {
    size_t i = 0;
    skipSpace(body, i);
    if (i >= body.size() || body[i] != '{') return "";
    ++i;
    while (i < body.size()) {
        skipSpace(body, i);
        if (i < body.size() && body[i] == '}') return "";
        std::string name;
        if (i >= body.size() || body[i] != '"' || !parseJsonString(body, i, name)) return "";
        skipSpace(body, i);
        if (i >= body.size() || body[i++] != ':') return "";
        skipSpace(body, i);
        if (i < body.size() && body[i] == '"') {
            std::string value;
            if (!parseJsonString(body, i, value)) return "";
            if (name == key) return value;
        } else if (!skipJsonValue(body, i)) {
            return "";
        }
        skipSpace(body, i);
        if (i < body.size() && body[i] == ',') ++i;
    }
    return "";
}

// Decodes RFC 2047 encoded words (=?UTF-8?B?...?= / =?UTF-8?Q?...?=) in a header value.
std::string decode_mime_header(const std::string& value) {
    std::string out;
    size_t i = 0;
    bool lastWasWord = false;
    while (i < value.size()) {
        size_t start = value.find("=?", i);
        if (start == std::string::npos) {
            out += value.substr(i);
            break;
        }
        size_t q1 = value.find('?', start + 2);
        size_t q2 = q1 == std::string::npos ? q1 : value.find('?', q1 + 1);
        size_t end = q2 == std::string::npos ? q2 : value.find("?=", q2 + 1);
        if (end == std::string::npos) {
            out += value.substr(i);
            break;
        }
        // Whitespace between two encoded words is dropped (RFC 2047 section 6.2).
        std::string between = value.substr(i, start - i);
        if (!(lastWasWord && trim(between).empty())) out += between;

        char enc = std::toupper(static_cast<unsigned char>(value[q1 + 1]));
        std::string text = value.substr(q2 + 1, end - q2 - 1);
        if (enc == 'B') {
            out += base64Decode(text);
        } else {
            for (size_t k = 0; k < text.size(); ++k) {
                if (text[k] == '_') out += ' ';
                else if (text[k] == '=' && k + 2 < text.size()) {
                    out += static_cast<char>(std::stoi(text.substr(k + 1, 2), nullptr, 16));
                    k += 2;
                } else out += text[k];
            }
        }
        lastWasWord = true;
        i = end + 2;
    }
    return out;
}

ParsedEmail parse_stored_email(const std::string& emailText) {
    ParsedEmail email;
    std::vector<std::string> lines = split(emailText, "\n");
    for (auto& line : lines) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
    }
    size_t i = 0;

    // Envelope line written by the SMTP server: From <sender> <time>
    if (i < lines.size() && lines[i].rfind("From <", 0) == 0) {
        size_t gt = lines[i].find('>');
        if (gt != std::string::npos) {
            email.sender = lines[i].substr(6, gt - 6);
            email.time = trim(lines[i].substr(gt + 1));
        }
        ++i;
    }

    // Header block: "Name: value" lines with folded continuations, ending at
    // a blank line. Older messages had only a Subject line before the body.
    static const std::regex headerLine("^[A-Za-z0-9-]+:.*");
    std::string lastHeader;
    while (i < lines.size()) {
        const std::string& line = lines[i];
        if (line.empty()) { ++i; break; }
        if ((line[0] == ' ' || line[0] == '\t') && !lastHeader.empty()) {
            email.headers[lastHeader] += " " + trim(line);
            ++i;
            continue;
        }
        if (!std::regex_match(line, headerLine)) break;
        size_t colon = line.find(':');
        lastHeader = toLower(line.substr(0, colon));
        email.headers[lastHeader] = trim(line.substr(colon + 1));
        ++i;
    }

    std::ostringstream body;
    for (size_t k = i; k < lines.size(); ++k) {
        body << lines[k];
        if (k + 1 < lines.size()) body << "\n";
    }
    email.body = body.str();
    while (!email.body.empty() && email.body.back() == '\n') email.body.pop_back();

    email.subject = decode_mime_header(email.headers["subject"]);
    if (email.headers.count("from") && email.sender.empty()) email.sender = email.headers["from"];
    email.to = decode_mime_header(email.headers["to"]);
    return email;
}

std::string generate_email_json(const std::string& hash, const std::string& emailText, const std::string& userEmail) {
    ParsedEmail email = parse_stored_email(emailText);
    // Cut the preview on a UTF-8 character boundary.
    size_t cut = std::min<size_t>(email.body.size(), 80);
    while (cut > 0 && cut < email.body.size() && (static_cast<unsigned char>(email.body[cut]) & 0xC0) == 0x80) --cut;

    std::ostringstream json;
    json << "{";
    json << "\"id\":\"" << escape_json(hash) << "\",";
    json << "\"sender\":\"" << escape_json(email.sender) << "\",";
    json << "\"recipient\":\"" << escape_json(email.to.empty() ? userEmail : email.to) << "\",";
    json << "\"time\":\"" << escape_json(email.time) << "\",";
    json << "\"subject\":\"" << escape_json(email.subject) << "\",";
    json << "\"preview\":\"" << escape_json(email.body.substr(0, cut)) << "\",";
    json << "\"content\":\"" << escape_json(email.body) << "\"";
    json << "}";
    return json.str();
}

std::string extract_compose_email_field(const std::string& body, const std::string& key) {
    return json_get_string(body, key);
}

std::string md5(const std::string& input) {
    unsigned char digest[MD5_DIGEST_LENGTH];
    MD5(reinterpret_cast<const unsigned char*>(input.c_str()), input.size(), digest);

    std::ostringstream ss;
    for (int i = 0; i < MD5_DIGEST_LENGTH; ++i) {
        ss << std::hex << std::setw(2) << std::setfill('0') << (int)digest[i];
    }
    return ss.str();
}
