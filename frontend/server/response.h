#ifndef RESPONSE_H
#define RESPONSE_H

#include <string>
#include <unordered_map>
#include <vector>

class Response {
public:
    // Constructor
    Response();
    
    // Set status code
    void setStatus(const std::string& status);
    
    // Set content type
    void setContentType(const std::string& contentType);
    
    // Set response body
    void setBody(const std::string& body);
    
    // Add a header
    void addHeader(const std::string& name, const std::string& value);
    
    // Add a cookie
    void addCookie(const std::string& name, const std::string& value, 
                  const std::string& path = "/", int maxAge = -1,
                  bool httpOnly = true, bool secure = false);
    
    // Set redirect
    void setRedirect(const std::string& url);
    
    // Use chunked transfer encoding
    void useChunkedEncoding(bool chunked);
    
    // Generate the response as a string
    std::string toString() const;
    
    // Generate response chunks for chunked encoding
    std::vector<std::string> toChunks(size_t chunkSize = 1024) const;
    
    // Static helper methods for common responses
    static Response notFound();
    static Response internalError(const std::string& message = "");
    static Response badRequest(const std::string& message = "");
    static Response unauthorized(const std::string& message = "");
    static Response forbidden(const std::string& message = "");
    
private:
    std::string status_;
    std::string contentType_;
    std::string body_;
    std::unordered_map<std::string, std::string> headers_;
    std::vector<std::string> cookies_;
    bool chunkedEncoding_;
    
    // Generate the headers section
    std::string generateHeaders() const;
};

#endif // RESPONSE_H 