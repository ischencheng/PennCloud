#include "response.h"
#include "constants.h"
#include "utils.h"
#include <sstream>

Response::Response() : 
    status_(http::OK), 
    contentType_(CONTENT_TYPE_HTML),
    chunkedEncoding_(false) {}

void Response::setStatus(const std::string& status) {
    status_ = status;
}

void Response::setContentType(const std::string& contentType) {
    contentType_ = contentType;
}

void Response::setBody(const std::string& body) {
    body_ = body;
}

void Response::addHeader(const std::string& name, const std::string& value) {
    headers_[name] = value;
}

void Response::addCookie(const std::string& name, const std::string& value, 
                        const std::string& path, int maxAge,
                        bool httpOnly, bool secure) {
    std::stringstream ss;
    ss << name << "=" << value;
    
    if (!path.empty()) {
        ss << "; Path=" << path;
    }
    
    if (maxAge >= 0) {
        ss << "; Max-Age=" << maxAge;
    }
    
    if (httpOnly) {
        ss << "; HttpOnly";
    }
    
    if (secure) {
        ss << "; Secure";
    }

    // Not sent on cross-site POSTs, which blocks CSRF on the form endpoints
    ss << "; SameSite=Lax";
    
    cookies_.push_back(ss.str());
}

void Response::setRedirect(const std::string& url) {
    setStatus(http::MOVED_TEMP);
    addHeader("Location", url);
    addHeader("Cache-Control", "no-cache");
    addHeader("X-Content-Type-Options", "nosniff");
    addHeader("Connection", "close");
    setBody("");
}

void Response::useChunkedEncoding(bool chunked) {
    chunkedEncoding_ = chunked;
}

std::string Response::toString() const {
    std::stringstream ss;
    
    // Add status line
    ss << "HTTP/1.1 " << status_ << "\r\n";
    
    // Add headers
    ss << generateHeaders();
    
    // Add empty line to separate headers from body
    ss << "\r\n";
    
    // Add body if not chunked
    if (!chunkedEncoding_ && !body_.empty()) {
        ss << body_;
    }
    
    return ss.str();
}

std::vector<std::string> Response::toChunks(size_t chunkSize) const {
    if (!chunkedEncoding_) {
        return {toString()};
    }
    
    // Create response headers
    std::stringstream ss;
    ss << "HTTP/1.1 " << status_ << "\r\n";
    ss << generateHeaders();
    ss << "\r\n";
    
    // First chunk is headers
    std::vector<std::string> chunks = {ss.str()};
    
    // Add body chunks
    std::vector<std::string> bodyChunks = encodeChunked(body_, chunkSize);
    chunks.insert(chunks.end(), bodyChunks.begin(), bodyChunks.end());
    
    return chunks;
}

std::string Response::generateHeaders() const {
    std::stringstream ss;
    
    // Add Content-Type
    ss << "Content-Type: " << contentType_ << "\r\n";
    
    // Add Transfer-Encoding or Content-Length
    if (chunkedEncoding_) {
        ss << "Transfer-Encoding: chunked\r\n";
    } else {
        // Always send Content-Length for persistent connections (even if 0)
        ss << "Content-Length: " << body_.size() << "\r\n";
    }
    
    // Add Date
    ss << "Date: " << getCurrentTime() << "\r\n";
    
    // Add Server
    ss << "Server: PennCloud\r\n";
    
    // Add additional headers
    for (const auto& header : headers_) {
        ss << header.first << ": " << header.second << "\r\n";
    }
    
    // Add cookies
    for (const auto& cookie : cookies_) {
        ss << "Set-Cookie: " << cookie << "\r\n";
    }
    
    return ss.str();
}

Response Response::notFound() {
    Response response;
    response.setStatus(http::NOT_FOUND);
    response.setContentType(CONTENT_TYPE_HTML);
    response.setBody("<html><head><title>404 Not Found</title></head>"
                     "<body><h1>404 Not Found</h1>"
                     "<p>The requested resource could not be found.</p></body></html>");
    return response;
}

Response Response::internalError(const std::string& message) {
    Response response;
    response.setStatus(http::INTERNAL_ERROR);
    response.setContentType(CONTENT_TYPE_HTML);
    
    std::string body = "<html><head><title>500 Internal Server Error</title></head>"
                       "<body><h1>500 Internal Server Error</h1>";
    
    if (!message.empty()) {
        body += "<p>" + message + "</p>";
    } else {
        body += "<p>An internal server error occurred.</p>";
    }
    
    body += "</body></html>";
    
    response.setBody(body);
    return response;
}

Response Response::badRequest(const std::string& message) {
    Response response;
    response.setStatus(http::BAD_REQUEST);
    response.setContentType(CONTENT_TYPE_HTML);
    
    std::string body = "<html><head><title>400 Bad Request</title></head>"
                       "<body><h1>400 Bad Request</h1>";
    
    if (!message.empty()) {
        body += "<p>" + message + "</p>";
    } else {
        body += "<p>The request could not be understood by the server.</p>";
    }
    
    body += "</body></html>";
    
    response.setBody(body);
    return response;
}

Response Response::unauthorized(const std::string& message) {
    Response response;
    response.setStatus(http::UNAUTHORIZED);
    response.setContentType(CONTENT_TYPE_HTML);
    response.addHeader("WWW-Authenticate", "Basic realm=\"PennCloud\"");
    
    std::string body = "<html><head><title>401 Unauthorized</title></head>"
                       "<body><h1>401 Unauthorized</h1>";
    
    if (!message.empty()) {
        body += "<p>" + message + "</p>";
    } else {
        body += "<p>Authentication is required to access this resource.</p>";
    }
    
    body += "</body></html>";
    
    response.setBody(body);
    return response;
}

Response Response::forbidden(const std::string& message) {
    Response response;
    response.setStatus(http::FORBIDDEN);
    response.setContentType(CONTENT_TYPE_HTML);
    
    std::string body = "<html><head><title>403 Forbidden</title></head>"
                       "<body><h1>403 Forbidden</h1>";
    
    if (!message.empty()) {
        body += "<p>" + message + "</p>";
    } else {
        body += "<p>You do not have permission to access this resource.</p>";
    }
    
    body += "</body></html>";
    
    response.setBody(body);
    return response;
} 