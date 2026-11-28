#include "request.h"
#include "utils.h"
#include <algorithm>
#include <cctype>
#include <iostream>
#include <sstream>
#include <string>

Request::Request() : method_(UNKNOWN) {}

bool Request::parse(const std::string& rawRequest) {
    // // Split the request into lines
    // std::vector<std::string> lines = split(rawRequest, "\r\n");
    
    // if (lines.empty()) {
    //     return false;
    // }
    
    // // Parse the request line
    // if (!parseRequestLine(lines[0])) {
    //     return false;
    // }
    
    // // Find the end of headers (empty line)
    // size_t i = 1;
    // std::vector<std::string> headerLines;
    
    // while (i < lines.size() && !lines[i].empty()) {
    //     headerLines.push_back(lines[i]);
    //     i++;
    // }
    
    // // Parse headers
    // parseHeaders(headerLines);
    
    // // Parse cookies from headers
    // parseCookies();
    
    // // Debug: print cookies
    // std::cout << "Cookies in request:" << std::endl;
    // for (const auto& cookie : cookies_) {
    //     std::cout << "  " << cookie.first << " = " << cookie.second << std::endl;
    // }
    
    // // The rest is the body
    // if (i < lines.size() - 1) {
    //     body_ = "";
    //     for (size_t j = i + 1; j < lines.size(); j++) {
    //         body_ += lines[j];
    //         if (j < lines.size() - 1) {
    //             body_ += "\r\n";
    //         }
    //     }
        
    //     // If this is a form post, parse the form data
    //     if (method_ == POST) {
    //         std::string contentType = toLower(getHeader("Content-Type"));
            
    //         if (contentType.find("application/x-www-form-urlencoded") == 0) {
    //             parseFormData();
    //         } else if (contentType.find("multipart/form-data") == 0) {
    //             parseMultipartFormData();
    //         }
    //     }
    // }
    
    // return true;

    /* ---------- 1) 先找头部与正文的分界 ---------- */
    size_t headerEnd = rawRequest.find("\r\n\r\n");
    if (headerEnd == std::string::npos) return false;  // 不完整

    std::string headerBlock = rawRequest.substr(0, headerEnd);
    if (!parseHeadersBlock(headerBlock)) return false;

    /* ---------- 2) 取出正文（保持原样，二进制安全） ---------- */
    body_ = rawRequest.substr(headerEnd + 4);        // 4 = strlen("\r\n\r\n")

    /* ---------- 3) 如有需要再解析表单 ---------- */
    if (method_ == POST) {
        std::string ct = toLower(getHeader("Content-Type"));
        if (ct.find("application/x-www-form-urlencoded") == 0) {
            parseFormData();
        } else if (ct.find("multipart/form-data") == 0) {
            parseMultipartFormData();
        }
    }
    return true;
}

Request::Method Request::getMethod() const {
    return method_;
}

std::string Request::getPath() const {
    return path_;
}

std::string Request::getVersion() const {
    return version_;
}

std::string Request::getParameter(const std::string& name) const {
    auto it = parameters_.find(name);
    if (it != parameters_.end()) {
        return it->second;
    }
    return "";
}

std::string Request::getHeader(const std::string& name) const {
    auto it = headers_.find(toLower(name));
    if (it != headers_.end()) {
        return it->second;
    }
    return "";
}

std::string Request::getCookie(const std::string& name) const {
    auto it = cookies_.find(name);
    if (it != cookies_.end()) {
        return it->second;
    }
    return "";
}

std::string Request::getBody() const {
    return body_;
}

bool Request::hasParameter(const std::string& name) const {
    return parameters_.find(name) != parameters_.end();
}

bool Request::hasHeader(const std::string& name) const {
    return headers_.find(toLower(name)) != headers_.end();
}

bool Request::hasCookie(const std::string& name) const {
    return cookies_.find(name) != cookies_.end();
}

const std::unordered_map<std::string, std::string>& Request::getParameters() const {
    return parameters_;
}

const std::unordered_map<std::string, std::string>& Request::getHeaders() const {
    return headers_;
}

const std::unordered_map<std::string, std::string>& Request::getCookies() const {
    return cookies_;
}

bool Request::isMultipartFormData() const {
    std::string contentType = toLower(getHeader("Content-Type"));
    return contentType.find("multipart/form-data") == 0;
}

std::string Request::getFormValue(const std::string& name) const {
    auto it = formFields_.find(name);
    if (it != formFields_.end()) {
        return it->second;
    }
    return "";
}

std::string Request::getFileContent(const std::string& fieldName) const {
    auto it = fileContents_.find(fieldName);
    if (it != fileContents_.end()) {
        return it->second;
    }
    return "";
}

std::string Request::getFileName(const std::string& fieldName) const {
    auto it = fileNames_.find(fieldName);
    if (it != fileNames_.end()) {
        return it->second;
    }
    return "";
}

bool Request::parseRequestLine(const std::string& line) {
    std::vector<std::string> parts = split(line, " ");
    
    if (parts.size() < 3) {
        return false;
    }
    
    // Parse method
    std::string methodStr = toUpper(parts[0]);
    if (methodStr == "GET") {
        method_ = GET;
    } else if (methodStr == "POST") {
        method_ = POST;
    } else if (methodStr == "HEAD") {
        method_ = HEAD;
    } else {
        method_ = UNKNOWN;
    }
    
    // Parse path and query parameters
    std::string fullPath = parts[1];
    size_t questionMarkPos = fullPath.find('?');
    
    if (questionMarkPos != std::string::npos) {
        path_ = fullPath.substr(0, questionMarkPos);
        std::string queryString = fullPath.substr(questionMarkPos + 1);
        parseQueryParameters(queryString);
    } else {
        path_ = fullPath;
    }
    
    // Parse HTTP version
    version_ = parts[2];
    
    return true;
}

void Request::parseQueryParameters(const std::string& queryString) {
    parameters_ = parseQueryString(queryString);
}

void Request::parseHeaders(const std::vector<std::string>& headerLines) {
    for (const auto& line : headerLines) {
        size_t colonPos = line.find(':');
        
        if (colonPos != std::string::npos) {
            std::string name = toLower(trim(line.substr(0, colonPos)));
            std::string value = trim(line.substr(colonPos + 1));
            
            headers_[name] = value;
        }
    }
}

void Request::parseCookies() {
    std::string cookieHeader = getHeader("Cookie");
    if (!cookieHeader.empty()) {
        std::unordered_map<std::string, std::string> parsedCookies = ::parseCookies(cookieHeader);
        cookies_ = parsedCookies;
    }
}

void Request::parseFormData() {
    std::unordered_map<std::string, std::string> parsedForm = ::parseFormData(body_);
    formFields_ = parsedForm;
}

void Request::parseMultipartFormData() {
    // Get the boundary from the Content-Type header
    std::string contentType = getHeader("Content-Type");
    size_t boundaryPos = contentType.find("boundary=");
    
    if (boundaryPos == std::string::npos) {
        return;
    }
    
    std::string boundary = contentType.substr(boundaryPos + 9);
    
    // Remove quotes if present
    if (boundary.size() >= 2 && boundary.front() == '"' && boundary.back() == '"') {
        boundary = boundary.substr(1, boundary.size() - 2);
    }
    
    std::string delimiter = "--" + boundary;
    std::string endDelimiter = delimiter + "--";
    
    // Split the body by the boundary delimiter
    std::vector<std::string> parts;
    size_t pos = 0;
    
    while (true) {
        size_t nextPos = body_.find(delimiter, pos);
        if (nextPos == std::string::npos) {
            break;
        }
        
        // Skip the header part
        if (pos > 0) {
            std::string part = body_.substr(pos, nextPos - pos);
            parts.push_back(part);
        }
        
        pos = nextPos + delimiter.size();
        
        // Check if this is the end delimiter
        if (body_.substr(pos, 2) == "--") {
            break;
        }
    }
    
    // Process each part
    for (const auto& part : parts) {
        // Skip empty parts
        if (part.empty() || part == "\r\n") {
            continue;
        }
        
        // Find the end of headers
        size_t headersEnd = part.find("\r\n\r\n");
        if (headersEnd == std::string::npos) {
            continue;
        }
        
        // Parse headers
        std::string headersStr = part.substr(0, headersEnd);
        std::vector<std::string> headerLines = split(headersStr, "\r\n");
        
        std::string name;
        std::string filename;
        std::string contentType;
        
        for (const auto& headerLine : headerLines) {
            std::string lowerLine = toLower(headerLine);
            if (lowerLine.find("content-disposition:") == 0) {
                // Extract name and filename
                size_t namePos = headerLine.find(" name=\"");
                if (namePos == std::string::npos) namePos = headerLine.find(";name=\"");
                if (namePos != std::string::npos) ++namePos;
                if (namePos != std::string::npos) {
                    size_t nameStart = namePos + 6;
                    size_t nameEnd = headerLine.find("\"", nameStart);
                    if (nameEnd != std::string::npos) {
                        name = headerLine.substr(nameStart, nameEnd - nameStart);
                    }
                }
                
                size_t filenamePos = headerLine.find("filename=\"");
                if (filenamePos != std::string::npos) {
                    size_t filenameStart = filenamePos + 10;
                    size_t filenameEnd = headerLine.find("\"", filenameStart);
                    if (filenameEnd != std::string::npos) {
                        filename = headerLine.substr(filenameStart, filenameEnd - filenameStart);
                    }
                }
            } else if (lowerLine.find("content-type:") == 0) {
                contentType = trim(headerLine.substr(13));
            }
        }
        
        // Extract content
        std::string content = part.substr(headersEnd + 4);
        // Remove trailing \r\n
        if (content.size() >= 2 && content.substr(content.size() - 2) == "\r\n") {
            content = content.substr(0, content.size() - 2);
        }
        
        if (!name.empty()) {
            if (!filename.empty()) {
                // This is a file upload
                fileContents_[name] = content;
                fileNames_[name] = filename;
            } else {
                // This is a regular form field
                formFields_[name] = content;
            }
        }
    }
} 

bool Request::parseHeadersBlock(const std::string& headerBlock) {
    std::vector<std::string> lines = split(headerBlock, "\r\n");
    if (lines.empty()) return false;

    if (!parseRequestLine(lines[0])) return false;

    /* 把 1…n 行作为 Header 解析 */
    std::vector<std::string> hdrLines(lines.begin() + 1, lines.end());
    parseHeaders(hdrLines);
    parseCookies();
    return true;
}