#ifndef REQUEST_H
#define REQUEST_H

#include <string>
#include <unordered_map>
#include <vector>

class Request {
public:
    // HTTP method types
    enum Method {
        GET,
        POST,
        HEAD,
        UNKNOWN
    };

    // Constructor
    Request();
    
    // Parse an HTTP request from string
    bool parse(const std::string& rawRequest);
    
    // Getters
    Method getMethod() const;
    std::string getPath() const;
    std::string getVersion() const;
    std::string getParameter(const std::string& name) const;
    std::string getHeader(const std::string& name) const;
    std::string getCookie(const std::string& name) const;
    std::string getBody() const;
    
    // Check if a request parameter exists
    bool hasParameter(const std::string& name) const;
    
    // Check if a request header exists
    bool hasHeader(const std::string& name) const;
    
    // Check if a cookie exists
    bool hasCookie(const std::string& name) const;
    
    // Get all query parameters
    const std::unordered_map<std::string, std::string>& getParameters() const;
    
    // Get all headers
    const std::unordered_map<std::string, std::string>& getHeaders() const;
    
    // Get all cookies
    const std::unordered_map<std::string, std::string>& getCookies() const;
    
    // Check if this is a multipart form data request
    bool isMultipartFormData() const;
    
    // Parse multipart form data
    void parseMultipartFormData();
    
    // Get a form value (for POST requests)
    std::string getFormValue(const std::string& name) const;
    
    // Get an uploaded file content (for POST requests with file uploads)
    std::string getFileContent(const std::string& fieldName) const;
    
    // Get an uploaded file name (for POST requests with file uploads)
    std::string getFileName(const std::string& fieldName) const;

    bool parseHeadersBlock(const std::string& headerBlock);
    
private:
    Method method_;
    std::string path_;
    std::string version_;
    std::unordered_map<std::string, std::string> parameters_;
    std::unordered_map<std::string, std::string> headers_;
    std::unordered_map<std::string, std::string> cookies_;
    std::string body_;
    
    // Multipart form data fields
    std::unordered_map<std::string, std::string> formFields_;
    std::unordered_map<std::string, std::string> fileContents_;
    std::unordered_map<std::string, std::string> fileNames_;
    
    // Parse the request line (first line of HTTP request)
    bool parseRequestLine(const std::string& line);
    
    // Parse query parameters from URL
    void parseQueryParameters(const std::string& queryString);
    
    // Parse HTTP headers
    void parseHeaders(const std::vector<std::string>& headerLines);
    
    // Parse cookies from Cookie header
    void parseCookies();
    
    // Parse form data (for application/x-www-form-urlencoded)
    void parseFormData();
};

#endif // REQUEST_H 