#ifndef UTILS_H
#define UTILS_H

#include <string>
#include <vector>
#include <unordered_map>
#include <functional>
#include <iomanip>
#include <sstream>
#include <chrono>
#include <ctime>
#include <map>

// String manipulation functions
std::string trim(const std::string& str);
std::vector<std::string> split(const std::string& str, const std::string& delimiter);
std::string toLower(const std::string& str);
std::string toUpper(const std::string& str);
std::string urlDecode(const std::string& str);
std::string urlEncode(const std::string& str);
std::string base64Encode(const std::string& str);
std::string base64Decode(const std::string& str);
std::string generateRandomId(size_t length);

// File functions
std::string getFileExtension(const std::string& filename);
bool fileExists(const std::string& path);
std::string readFile(const std::string& path);
bool writeFile(const std::string& path, const std::string& content);
std::string getMimeType(const std::string& filename);

// HTTP related functions
std::unordered_map<std::string, std::string> parseQueryString(const std::string& query);
std::unordered_map<std::string, std::string> parseFormData(const std::string& body);
std::unordered_map<std::string, std::string> parseCookies(const std::string& cookieHeader);

// Date/time functions
std::string getCurrentTime();
std::string formatTime(time_t time);

// Template functions
std::string renderTemplate(const std::string& templateStr, 
                          const std::unordered_map<std::string, std::string>& variables);

// Networking functions
bool isPortAvailable(int port);
std::string getLocalIpAddress();

// For chunked transfer encoding
std::vector<std::string> encodeChunked(const std::string& content, size_t chunkSize = 1024);
std::string decodeChunked(const std::string& chunkedContent);

// File size formatting
std::string formatFileSize(const std::string& sizeStr);

// Date/time utilities
std::string getCurrentTimeStr();

// Escape text for HTML element content and attribute values
std::string htmlEscape(const std::string& str);

// RZ: email utils
std::vector<std::string> split_hash(const std::string& s, char delimiter);
std::string join_hash(const std::vector<std::string>& items, char delimiter = ',');
std::string escape_json(const std::string& input);
std::string generate_email_json(const std::string& hash, const std::string& emailText, const std::string& userEmail);
std::string extract_compose_email_field(const std::string& body, const std::string& key);

// String value of a top-level key in a JSON object ("" when absent)
std::string json_get_string(const std::string& body, const std::string& key);

// Stored mail: "From <sender> <time>" envelope line, RFC 5322 headers, body
struct ParsedEmail {
    std::string sender, time, subject, to, body;
    std::map<std::string, std::string> headers;   // lower-case names
};
ParsedEmail parse_stored_email(const std::string& emailText);
std::string decode_mime_header(const std::string& value);
std::string md5(const std::string& input);


#endif // UTILS_H 