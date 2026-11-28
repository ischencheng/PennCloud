#ifndef CONSTANTS_H
#define CONSTANTS_H

#include <string>
#include <unordered_map>

// HTTP response status codes
namespace http {
    inline constexpr const char* OK                 = "200 OK";
    inline constexpr const char* CREATED            = "201 Created";
    inline constexpr const char* NO_CONTENT         = "204 No Content";
    inline constexpr const char* MOVED_TEMP         = "302 Found";
    inline constexpr const char* BAD_REQUEST        = "400 Bad Request";
    inline constexpr const char* UNAUTHORIZED       = "401 Unauthorized";
    inline constexpr const char* FORBIDDEN          = "403 Forbidden";
    inline constexpr const char* NOT_FOUND          = "404 Not Found";
    inline constexpr const char* METHOD_NOT_ALLOWED = "405 Method Not Allowed";
    inline constexpr const char* CONFLICT           = "409 Conflict";
    inline constexpr const char* PAYLOAD_TOO_LARGE  = "413 Payload Too Large";
    inline constexpr const char* INTERNAL_ERROR     = "500 Internal Server Error";
    }

// Content types
#define CONTENT_TYPE_HTML "text/html; charset=utf-8"
#define CONTENT_TYPE_TEXT "text/plain"
#define CONTENT_TYPE_JSON "application/json"
#define CONTENT_TYPE_JPEG "image/jpeg"
#define CONTENT_TYPE_PNG "image/png"
#define CONTENT_TYPE_PDF "application/pdf"
#define CONTENT_TYPE_OCTET "application/octet-stream"
#define CONTENT_TYPE_FORM "application/x-www-form-urlencoded"
#define CONTENT_TYPE_MULTIPART "multipart/form-data"

// Cookie settings
#define COOKIE_SESSION_NAME "sid"
const int COOKIE_MAX_AGE = 3600 * 24 * 7; // 1 week

// Server settings
namespace server_const {
    inline constexpr int DEFAULT_PORT = 8000;
    inline constexpr int DEFAULT_ADMIN_PORT = 8080;
    inline constexpr int MAX_CONNECTIONS = 1024;
    inline constexpr int REQUEST_BUFFER_SIZE = 8192;
    } 

// Paths
#define HTML_PATH "./html/"
#define TEMPLATES_PATH "./templates/"

// Storage limits
const long long STORAGE_TOTAL_BYTES = 1024LL * 1024 * 1024; // 1 GB
// Each chunk is one KVS cell and is replicated in one gRPC message, which
// must stay under the 4 MB default gRPC limit.
const size_t CHUNK_SIZE_BYTES = 1024 * 1024; // 1 MB

// HTTP Server limits
const size_t MAX_HEADER_SIZE = 64 * 1024; // 64 KB
const size_t MAX_UPLOAD_SIZE = 100 * 1024 * 1024; // 100 MB

// Mime type mappings
const std::unordered_map<std::string, std::string> MIME_TYPES = {
    {".html", CONTENT_TYPE_HTML},
    {".txt", CONTENT_TYPE_TEXT},
    {".json", CONTENT_TYPE_JSON},
    {".jpg", CONTENT_TYPE_JPEG},
    {".jpeg", CONTENT_TYPE_JPEG},
    {".png", CONTENT_TYPE_PNG},
    {".pdf", CONTENT_TYPE_PDF},
    {".gif", "image/gif"},
    {".svg", "image/svg+xml"},
    {".css", "text/css"},
    {".js", "application/javascript"},
    {".csv", "text/csv"},
    {".md", "text/markdown"},
    {".zip", "application/zip"},
    {".mp4", "video/mp4"},
    {".mkv", "video/x-matroska"},
    {".mp3", "audio/mpeg"},
    {"", CONTENT_TYPE_OCTET}
};

#endif // CONSTANTS_H 