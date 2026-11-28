#include "http_server.h"
#include "load_balancer.h"
#include "constants.h"
#include "utils.h"
#include "auth.h"
#include "drive.h"
#include "mailbox.h"
#include <algorithm>
#include <iostream>
#include <fstream>
#include <string>
#include <thread>
#include <chrono>
#include <csignal>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "../../KVS/gen/kvs.grpc.pb.h"
#include "../../KVS/util.h"

using grpc::Channel;
using grpc::ClientContext;
using grpc::Status;
using grpc::Server;
using grpc::ServerBuilder;
using grpc::ServerContext;
using grpc::ServerWriter;
using grpc::ClientReader;

using kvs::CoordinatorService;
using kvs::RegisterReq;
using kvs::RegisterResp;
using kvs::DeregisterReq;
using kvs::DeregisterResp;
using kvs::PingReq;
using kvs::PingResp;
using kvs::Empty;
using kvs::ClusterInfo;
using kvs::LoadBalancerService;
using kvs::RegisterLoadBalancerReq;
using kvs::RegisterLoadBalancerResp;
using kvs::DeregisterLoadBalancerReq;
using kvs::DeregisterLoadBalancerResp;
using kvs::LoadBalancerInfo;
using kvs::ServerInfoProto;
using kvs::ServerPingReq;
using kvs::ServerPingResp;

// Global flags
bool isRunning = true;
bool isLoadBalancer = false;

// Global server/balancer objects
HttpServer* server = nullptr;
LoadBalancer* balancer = nullptr;

// Signal handler
void signalHandler(int signal) {
    std::cout << "Received signal " << signal << std::endl;
    isRunning = false;
}

// Wait for a signal to stop the server
void waitForSignal() {
    while (isRunning) {
        sleep(1); // Use POSIX sleep instead of C++ sleep_for
    }
}

// Display usage
void showUsage(const std::string& programName) {
    std::cout << "Usage: " << programName << " [options]" << std::endl;
    std::cout << "Options:" << std::endl;
    std::cout << "  -p, --port PORT        Port to listen on (default: 8000)" << std::endl;
    std::cout << "  -c, --coordinator HOST:PORT  Coordinator address (default: localhost:9000)" << std::endl;
    std::cout << "  -b, --load-balancer    Run as load balancer" << std::endl;
    std::cout << "  -s, --servers FILE     Servers file (for load balancer)" << std::endl;
    std::cout << "  -h, --help             Show this help" << std::endl;
}

// Parse coordinator address
void parseCoordinatorAddress(const std::string& address, std::string& host, int& port) {
    size_t colonPos = address.find(':');
    if (colonPos == std::string::npos) {
        host = address;
        port = 9000;  // Default port
    } else {
        host = address.substr(0, colonPos);
        try {
            port = std::stoi(address.substr(colonPos + 1));
        } catch (...) {
            port = 9000;  // Default port
        }
    }
}

// ---------------------------------------------------------------------------
// Handler helpers
// ---------------------------------------------------------------------------

namespace {

using Vars = std::unordered_map<std::string, std::string>;

std::string currentUser(const Request& req, StoreClient& store) {
    return auth::sessionUser(store, req.getCookie(COOKIE_SESSION_NAME));
}

std::string renderPage(const std::string& name, const Vars& vars) {
    return renderTemplate(readFile(std::string(TEMPLATES_PATH) + name), vars);
}

void errorPage(Response& res, const char* status, const std::string& title, const std::string& message,
               const std::string& actionUrl = "/dashboard", const std::string& actionText = "Back to Dashboard") {
    res.setStatus(status);
    res.setContentType("text/html; charset=utf-8");
    res.setBody(renderPage("error.html", {
        {"error_code", std::string(status).substr(0, 3)},
        {"error_title", htmlEscape(title)},
        {"error_message", htmlEscape(message)},
        {"action_url", htmlEscape(actionUrl)},
        {"action_text", htmlEscape(actionText)},
    }));
}

void sendJson(Response& res, const char* status, const std::string& json) {
    res.setStatus(status);
    res.setContentType("application/json; charset=utf-8");
    res.setBody(json);
}

void jsonError(Response& res, const char* status, const std::string& message) {
    sendJson(res, status, "{\"error\":\"" + escape_json(message) + "\"}");
}

void clearSessionCookie(Response& res) {
    res.addCookie(COOKIE_SESSION_NAME, "", "/", 0, true, false);
}

// State-changing endpoints only accept POST, so a link or an <img> on another
// page cannot trigger them.
bool requirePost(const Request& req, Response& res) {
    if (req.getMethod() == Request::POST) return true;
    res.setStatus(http::METHOD_NOT_ALLOWED);
    res.addHeader("Allow", "POST");
    res.setContentType(CONTENT_TYPE_TEXT);
    res.setBody("Use POST for this endpoint");
    return false;
}

// Drive actions finish with a redirect back to the folder; failures are shown
// as a banner on that page.
void backToDrive(Response& res, const std::string& path, drive::Status status) {
    std::string url = "/drive?path=" + urlEncode(path);
    if (status != drive::Status::OK) url += "&error=" + urlEncode(drive::message(status));
    res.setRedirect(url);
}

std::string pathParam(const std::string& raw) {
    return drive::normalizePath(raw.empty() ? "/" : raw);
}

std::string mailAddress(const std::string& username) {
    return username + mailbox::DOMAIN_SUFFIX;
}

std::string smtpHost() {
    const char* host = getenv("PENNCLOUD_SMTP_HOST");
    return host ? host : "127.0.0.1";
}

int smtpPort() {
    const char* port = getenv("PENNCLOUD_SMTP_PORT");
    return port ? std::atoi(port) : 2500;
}

// Trash entries that came from the sent folder carry an "s:" prefix.
std::string trashTarget(const std::string& entry) {
    return entry.rfind("s:", 0) == 0 ? entry.substr(2) : entry;
}

void listMailFolder(const Request& req, Response& res, StoreClient& store, const std::string& folder) {
    std::string username = currentUser(req, store);
    if (username.empty()) {
        jsonError(res, http::UNAUTHORIZED, "Please log in");
        return;
    }
    const std::string address = mailAddress(username);
    std::string json = "[";
    for (const auto& entry : mailbox::readIndex(store, address, folder)) {
        std::string id = trashTarget(entry);
        std::string raw = store.get(address, id);
        if (raw.empty()) continue;
        if (json.size() > 1) json += ",";
        json += generate_email_json(id, raw, address);
    }
    json += "]";
    sendJson(res, http::OK, json);
}

// Small standalone confirmation page (logout, account deleted)
void messagePage(Response& res, const std::string& title, const std::string& color,
                 const std::string& text, const std::string& link, const std::string& linkText) {
    std::stringstream content;
    content << "<html><head><title>" << title << "</title>";
    content << "<style>body { font-family: Arial, sans-serif; margin: 0; padding: 20px; display: flex; justify-content: center; align-items: center; height: 100vh; background-color: #f5f5f5; } .container { width: 400px; padding: 30px; background-color: white; border-radius: 8px; box-shadow: 0 2px 10px rgba(0, 0, 0, 0.1); text-align: center; } h1 { color: " << color << "; margin-bottom: 20px; } a { display: inline-block; padding: 10px 20px; background-color: #4285f4; color: white; text-decoration: none; border-radius: 4px; }</style></head><body>";
    content << "<div class='container'><h1>" << title << "</h1>";
    if (!text.empty()) content << "<p>" << text << "</p>";
    content << "<a href='" << link << "'>" << linkText << "</a></div></body></html>";
    res.setContentType("text/html; charset=utf-8");
    res.setBody(content.str());
}

std::string formatBanner(const std::string& message) {
    if (message.empty()) return "";
    return "<div class=\"error-banner\">" + htmlEscape(message) + "</div>";
}

}  // namespace

// Register handlers for http server
void registerHandlers(HttpServer& server) {
    // Root path (redirect to login or dashboard)
    server.registerHandler("/", [](const Request& req, Response& res, StoreClient& store) {
        res.setRedirect(currentUser(req, store).empty() ? "/login" : "/dashboard");
    });

    // Default handler: static files under HTML_PATH
    server.registerHandler("*", [](const Request& req, Response& res, StoreClient& store) {
        std::string path = req.getPath();
        if (path == "/") {
            path = "/index.html";
        }
        // Never serve anything outside HTML_PATH
        if (path.find("..") != std::string::npos) {
            res = Response::notFound();
            return;
        }
        std::string filePath = HTML_PATH + path.substr(1);
        if (fileExists(filePath)) {
            res.setContentType(getMimeType(filePath));
            res.setBody(readFile(filePath));
            return;
        }
        res = Response::notFound();
    });

    // Login page
    server.registerHandler("/login", [](const Request& req, Response& res, StoreClient& store) {
        if (req.getMethod() != Request::POST) {
            res.setBody(renderPage("login.html", {{"error", ""}}));
            return;
        }

        std::string username = trim(req.getFormValue("username"));
        std::string password = req.getFormValue("password");
        if (!auth::checkLogin(store, username, password)) {
            res.setBody(renderPage("login.html", {{"error", "Invalid username or password"}}));
            return;
        }

        std::string sessionId = auth::createSession(store, username);
        if (sessionId.empty()) {
            res.setBody(renderPage("login.html", {{"error", "Login is temporarily unavailable, please try again"}}));
            return;
        }
        res.addCookie(COOKIE_SESSION_NAME, sessionId, "/", COOKIE_MAX_AGE, true, false);
        res.setRedirect("/dashboard");
    });

    // Signup page
    server.registerHandler("/signup", [](const Request& req, Response& res, StoreClient& store) {
        if (req.getMethod() != Request::POST) {
            res.setBody(renderPage("signup.html", {{"error", ""}}));
            return;
        }

        std::string username = trim(req.getFormValue("username"));
        std::string password = req.getFormValue("password");
        std::string confirmPassword = req.getFormValue("confirm_password");

        std::string error;
        if (!auth::isValidUsername(username)) {
            error = "Usernames are 1-32 letters, digits, '.', '_' or '-'.";
        } else if (password.empty() || password != confirmPassword) {
            error = "Passwords are empty or do not match.";
        } else {
            switch (auth::createUser(store, username, password)) {
                case auth::SignupResult::OK:
                    res.setRedirect("/login");
                    return;
                case auth::SignupResult::TAKEN:
                    error = "Username already exists.";
                    break;
                case auth::SignupResult::ERROR:
                    error = "Signup is temporarily unavailable, please try again.";
                    break;
            }
        }
        res.setBody(renderPage("signup.html", {{"error", htmlEscape(error)}}));
    });

    // Home page (redirects to dashboard)
    server.registerHandler("/home", [](const Request& req, Response& res, StoreClient& store) {
        res.setRedirect("/dashboard");
    });

    // Dashboard page (requires login)
    server.registerHandler("/dashboard", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }

        long long used = drive::Drive(store, username).usage();
        int percentage = static_cast<int>(std::min(100LL, used * 100 / STORAGE_TOTAL_BYTES));
        res.setBody(renderPage("dashboard.html", {
            {"username", htmlEscape(username)},
            {"storage_used_formatted", formatFileSize(std::to_string(used))},
            {"storage_total_formatted", formatFileSize(std::to_string(STORAGE_TOTAL_BYTES))},
            {"storage_percentage", std::to_string(percentage)},
        }));
    });

    // Drive page (requires login)
    server.registerHandler("/drive", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }

        drive::Drive drv(store, username);
        std::string currentPath = pathParam(req.getParameter("path"));
        if (currentPath.empty() || !drv.folderExists(currentPath)) {
            backToDrive(res, "/", drive::Status::NOT_FOUND);
            return;
        }

        const std::string path = htmlEscape(currentPath);
        std::string items;

        if (currentPath != "/") {
            std::string parentPath = currentPath.substr(0, currentPath.find_last_of('/'));
            if (parentPath.empty()) parentPath = "/";
            items += "<div class=\"file-item folder-item\">"
                     "<div class=\"file-name\"><i class=\"file-icon fas fa-folder\"></i>.. (Parent Directory)</div>"
                     "<div class=\"file-type\">Folder</div><div class=\"file-size\">-</div>"
                     "<div class=\"file-actions\"><a href=\"/drive?path=" + htmlEscape(urlEncode(parentPath)) +
                     "\" class=\"file-action-btn\"><i class=\"fas fa-folder-open\"></i></a></div></div>";
        }

        for (const auto& folder : drv.listFolders(currentPath)) {
            const std::string name = htmlEscape(folder);
            const std::string link = htmlEscape(urlEncode(drive::joinPath(currentPath, folder)));
            items += "<div class=\"file-item folder-item\">"
                     "<div class=\"file-name\"><i class=\"file-icon fas fa-folder\"></i><a href=\"/drive?path=" + link + "\">" + name + "</a></div>"
                     "<div class=\"file-type\">Folder</div><div class=\"file-size\">-</div>"
                     "<div class=\"file-actions\">"
                     "<a href=\"/drive?path=" + link + "\" class=\"file-action-btn\"><i class=\"fas fa-folder-open\"></i></a>"
                     "<button class=\"file-action-btn rename-btn\" data-name=\"" + name + "\" data-type=\"folder\" data-path=\"" + path + "\"><i class=\"fas fa-edit\"></i></button>"
                     "<button class=\"file-action-btn move-btn\" data-name=\"" + name + "\" data-type=\"folder\" data-path=\"" + path + "\"><i class=\"fas fa-arrows-alt\"></i></button>"
                     "<button class=\"file-action-btn delete-folder-btn\" data-folder=\"" + name + "\" data-path=\"" + path + "\"><i class=\"fas fa-trash\"></i></button>"
                     "</div></div>";
        }

        for (const auto& file : drv.listFiles(currentPath)) {
            const std::string name = htmlEscape(file.name);
            items += "<div class=\"file-item\">"
                     "<div class=\"file-name\"><i class=\"file-icon fas fa-file\"></i>" + name + "</div>"
                     "<div class=\"file-type\">" + htmlEscape(file.type) + "</div>"
                     "<div class=\"file-size\">" + formatFileSize(std::to_string(file.size)) + "</div>"
                     "<div class=\"file-actions\">"
                     "<button class=\"file-action-btn download-btn\" data-filename=\"" + name + "\" data-path=\"" + path + "\"><i class=\"fas fa-download\"></i></button>"
                     "<button class=\"file-action-btn rename-btn\" data-name=\"" + name + "\" data-type=\"file\" data-path=\"" + path + "\"><i class=\"fas fa-edit\"></i></button>"
                     "<button class=\"file-action-btn move-btn\" data-name=\"" + name + "\" data-type=\"file\" data-path=\"" + path + "\"><i class=\"fas fa-arrows-alt\"></i></button>"
                     "<button class=\"file-action-btn delete-btn\" data-filename=\"" + name + "\" data-path=\"" + path + "\"><i class=\"fas fa-trash\"></i></button>"
                     "</div></div>";
        }

        res.setBody(renderPage("drive.html", {
            {"username", htmlEscape(username)},
            {"current_path", path},
            {"file_list_items", items},
            {"empty_state_style", items.empty() ? "display: block;" : "display: none;"},
            {"error_banner", formatBanner(req.getParameter("error"))},
        }));
    });

    // Upload file endpoint
    server.registerHandler("/upload", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        if (!requirePost(req, res)) return;

        std::string currentPath = pathParam(req.getFormValue("path"));
        std::string fileName = req.getFileName("file");
        if (!req.isMultipartFormData() || fileName.empty()) {
            backToDrive(res, currentPath.empty() ? "/" : currentPath, drive::Status::BAD_NAME);
            return;
        }
        if (currentPath.empty()) {
            backToDrive(res, "/", drive::Status::NOT_FOUND);
            return;
        }
        // Browsers on Windows may send a full path as the file name
        fileName = fileName.substr(fileName.find_last_of("/\\") + 1);

        drive::Drive drv(store, username);
        backToDrive(res, currentPath, drv.upload(currentPath, fileName, req.getFileContent("file")));
    });

    // Download file endpoint
    server.registerHandler("/download", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }

        std::string fileName = req.getParameter("file");
        std::string filePath = pathParam(req.getParameter("path"));
        std::string content, type;
        drive::Status status = filePath.empty() ? drive::Status::NOT_FOUND
                             : drive::Drive(store, username).download(filePath, fileName, content, type);
        if (status != drive::Status::OK) {
            errorPage(res, status == drive::Status::NOT_FOUND ? http::NOT_FOUND : http::INTERNAL_ERROR,
                      "Download failed", drive::message(status), "/drive", "Back to Drive");
            return;
        }

        // ASCII fallback plus the exact UTF-8 name (RFC 6266)
        std::string asciiName;
        for (unsigned char c : fileName) asciiName += (c >= 0x20 && c < 0x7f && c != '"' && c != '\\') ? c : '_';
        res.addHeader("Content-Disposition", "attachment; filename=\"" + asciiName +
                      "\"; filename*=UTF-8''" + urlEncode(fileName));
        res.addHeader("X-Content-Type-Options", "nosniff");
        res.setContentType(type);
        res.setBody(content);
    });

    // Delete file endpoint
    server.registerHandler("/delete", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        if (!requirePost(req, res)) return;

        std::string filePath = pathParam(req.getFormValue("path"));
        drive::Status status = filePath.empty() ? drive::Status::NOT_FOUND
                             : drive::Drive(store, username).removeFile(filePath, req.getFormValue("file"));
        backToDrive(res, filePath.empty() ? "/" : filePath, status);
    });

    // Create folder endpoint
    server.registerHandler("/create-folder", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        if (!requirePost(req, res)) return;

        std::string currentPath = pathParam(req.getFormValue("current_path"));
        drive::Status status = currentPath.empty() ? drive::Status::NOT_FOUND
                             : drive::Drive(store, username).createFolder(currentPath, trim(req.getFormValue("folder_name")));
        backToDrive(res, currentPath.empty() ? "/" : currentPath, status);
    });

    // Delete folder endpoint
    server.registerHandler("/delete-folder", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        if (!requirePost(req, res)) return;

        std::string currentPath = pathParam(req.getFormValue("path"));
        drive::Status status = currentPath.empty() ? drive::Status::NOT_FOUND
                             : drive::Drive(store, username).removeFolder(currentPath, req.getFormValue("folder"));
        backToDrive(res, currentPath.empty() ? "/" : currentPath, status);
    });

    // Rename file endpoint
    server.registerHandler("/rename-file", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        if (!requirePost(req, res)) return;

        std::string currentPath = pathParam(req.getFormValue("current_path"));
        drive::Status status = currentPath.empty() ? drive::Status::NOT_FOUND
                             : drive::Drive(store, username).renameFile(currentPath, req.getFormValue("old_name"),
                                                                        trim(req.getFormValue("new_name")));
        backToDrive(res, currentPath.empty() ? "/" : currentPath, status);
    });

    // Rename folder endpoint
    server.registerHandler("/rename-folder", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        if (!requirePost(req, res)) return;

        std::string currentPath = pathParam(req.getFormValue("current_path"));
        drive::Status status = currentPath.empty() ? drive::Status::NOT_FOUND
                             : drive::Drive(store, username).renameFolder(currentPath, req.getFormValue("old_name"),
                                                                          trim(req.getFormValue("new_name")));
        backToDrive(res, currentPath.empty() ? "/" : currentPath, status);
    });

    // Move file endpoint
    server.registerHandler("/move-file", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        if (!requirePost(req, res)) return;

        std::string sourcePath = pathParam(req.getFormValue("source_path"));
        std::string destPath = pathParam(req.getFormValue("dest_path"));
        drive::Status status = sourcePath.empty() || destPath.empty() ? drive::Status::NOT_FOUND
                             : drive::Drive(store, username).moveFile(sourcePath, req.getFormValue("file_name"), destPath);
        backToDrive(res, sourcePath.empty() ? "/" : sourcePath, status);
    });

    // Move folder endpoint
    server.registerHandler("/move-folder", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        if (!requirePost(req, res)) return;

        std::string sourcePath = pathParam(req.getFormValue("source_path"));
        std::string destPath = pathParam(req.getFormValue("dest_path"));
        drive::Status status = sourcePath.empty() || destPath.empty() ? drive::Status::NOT_FOUND
                             : drive::Drive(store, username).moveFolder(sourcePath, req.getFormValue("folder_name"), destPath);
        backToDrive(res, sourcePath.empty() ? "/" : sourcePath, status);
    });

    // List files endpoint (JSON API)
    server.registerHandler("/api/files", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            jsonError(res, http::UNAUTHORIZED, "Unauthorized");
            return;
        }

        drive::Drive drv(store, username);
        std::string currentPath = pathParam(req.getParameter("path"));
        if (currentPath.empty() || !drv.folderExists(currentPath)) {
            jsonError(res, http::NOT_FOUND, "Folder not found");
            return;
        }

        std::string json = "{\"path\":\"" + escape_json(currentPath) + "\",\"folders\":[";
        bool first = true;
        for (const auto& folder : drv.listFolders(currentPath)) {
            json += std::string(first ? "" : ",") + "\"" + escape_json(folder) + "\"";
            first = false;
        }
        json += "],\"files\":[";
        first = true;
        for (const auto& file : drv.listFiles(currentPath)) {
            json += std::string(first ? "" : ",") +
                    "{\"name\":\"" + escape_json(file.name) + "\"," +
                    "\"size\":" + std::to_string(file.size) + "," +
                    "\"type\":\"" + escape_json(file.type) + "\"," +
                    "\"date\":\"" + escape_json(file.date) + "\"}";
            first = false;
        }
        json += "]}";
        sendJson(res, http::OK, json);
    });

    // Mail page (requires login)
    server.registerHandler("/mail", [](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        res.setBody(renderPage("mail.html", {{"username", htmlEscape(username)}}));
    });

    // Settings page (requires login)
    auto renderSettings = [](Response& res, StoreClient& store, const std::string& username,
                             const std::string& error, const std::string& success) {
        res.setBody(renderPage("settings.html", {
            {"username", htmlEscape(username)},
            {"email", htmlEscape(mailAddress(username))},
            {"error_message", htmlEscape(error)},
            {"success_message", htmlEscape(success)},
        }));
    };

    server.registerHandler("/settings", [renderSettings](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        renderSettings(res, store, username, "",
                       req.getParameter("saved") == "password" ? "Your password has been changed." : "");
    });

    // Password change
    server.registerHandler("/settings/password", [renderSettings](const Request& req, Response& res, StoreClient& store) {
        std::string username = currentUser(req, store);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        if (req.getMethod() != Request::POST) {
            res.setRedirect("/settings");
            return;
        }

        std::string newPassword = req.getFormValue("new_password");
        if (!auth::checkLogin(store, username, req.getFormValue("current_password"))) {
            renderSettings(res, store, username, "Current password is incorrect.", "");
        } else if (newPassword.empty() || newPassword != req.getFormValue("confirm_password")) {
            renderSettings(res, store, username, "New passwords are empty or do not match.", "");
        } else if (!store.put("users:" + username, "password", auth::hashPassword(newPassword))) {
            renderSettings(res, store, username, "Could not save the new password, please try again.", "");
        } else {
            res.setRedirect("/settings?saved=password");
        }
    });

    // Account deletion
    server.registerHandler("/account/delete", [](const Request& req, Response& res, StoreClient& store) {
        std::string sessionId = req.getCookie(COOKIE_SESSION_NAME);
        std::string username = auth::sessionUser(store, sessionId);
        if (username.empty()) {
            res.setRedirect("/login");
            return;
        }
        if (!requirePost(req, res)) return;

        drive::Drive(store, username).removeEverything();

        const std::string address = mailAddress(username);
        for (const char* folder : {"inbox", "sent", "trash"}) {
            for (const auto& entry : mailbox::readIndex(store, address, folder)) {
                store.del(address, trashTarget(entry));
            }
            store.del(mailbox::indexRow(address), folder);
        }

        for (const char* col : {"password", "uid", "display_name", "email", "created"}) {
            store.del("users:" + username, col);
        }
        auth::endSession(store, sessionId);
        clearSessionCookie(res);
        messagePage(res, "Account Deleted", "#d93025", "Your account has been permanently deleted.",
                    "/signup", "Sign Up");
    });

    // Calendar page (redirects to dashboard)
    server.registerHandler("/calendar", [](const Request& req, Response& res, StoreClient& store) {
        res.setRedirect("/dashboard");
    });

    // Logout
    server.registerHandler("/logout", [](const Request& req, Response& res, StoreClient& store) {
        auth::endSession(store, req.getCookie(COOKIE_SESSION_NAME));
        clearSessionCookie(res);
        messagePage(res, "You have been logged out", "#4285f4", "", "/login", "Log In Again");
    });

    // ------------------------------------------------------------------
    // Webmail JSON API
    // ------------------------------------------------------------------
    server.registerHandler("/api/inbox", [](const Request& req, Response& res, StoreClient& store) {
        listMailFolder(req, res, store, "inbox");
    });

    server.registerHandler("/api/sent", [](const Request& req, Response& res, StoreClient& store) {
        listMailFolder(req, res, store, "sent");
    });

    server.registerHandler("/api/trash", [](const Request& req, Response& res, StoreClient& store) {
        listMailFolder(req, res, store, "trash");
    });

    // Body: {"to": "bob, carol@example.com", "subject": "...", "message": "..."}
    server.registerHandler("/api/sendemail", [](const Request& req, Response& res, StoreClient& store) {
        if (!requirePost(req, res)) return;
        std::string username = currentUser(req, store);
        if (username.empty()) {
            jsonError(res, http::UNAUTHORIZED, "Please log in");
            return;
        }

        std::string body = req.getBody();
        std::string subject = json_get_string(body, "subject");
        std::string message = json_get_string(body, "message");
        std::vector<std::string> recipients;
        std::string bad;
        if (!mailbox::parseRecipients(json_get_string(body, "to"), recipients, bad)) {
            jsonError(res, http::BAD_REQUEST, "Invalid recipient: " + bad);
            return;
        }
        if (subject.empty() && message.empty()) {
            jsonError(res, http::BAD_REQUEST, "The message is empty");
            return;
        }

        const std::string from = mailAddress(username);
        std::string raw = mailbox::buildMessage(from, recipients, subject, message);
        std::string error;
        if (!mailbox::smtpSend(smtpHost(), smtpPort(), from, recipients, raw, error)) {
            jsonError(res, "502 Bad Gateway", "Could not send: " + error);
            return;
        }
        if (mailbox::deliver(store, from, "sent", from, raw).empty()) {
            jsonError(res, http::INTERNAL_ERROR, "Sent, but the copy in Sent could not be saved");
            return;
        }
        sendJson(res, http::OK, "{\"status\":\"sent\"}");
    });

    // Body: {"id": "<hash>", "folder": "inbox"|"sent"}; moves the mail to trash
    server.registerHandler("/api/delete-email", [](const Request& req, Response& res, StoreClient& store) {
        if (!requirePost(req, res)) return;
        std::string username = currentUser(req, store);
        if (username.empty()) {
            jsonError(res, http::UNAUTHORIZED, "Please log in");
            return;
        }

        std::string id = json_get_string(req.getBody(), "id");
        std::string folder = json_get_string(req.getBody(), "folder");
        if (folder.empty()) folder = "inbox";
        if (id.empty() || (folder != "inbox" && folder != "sent")) {
            jsonError(res, http::BAD_REQUEST, "Missing email id or bad folder");
            return;
        }

        const std::string address = mailAddress(username);
        std::string trashEntry = folder == "sent" ? "s:" + id : id;
        if (!mailbox::addToIndex(store, address, "trash", trashEntry) ||
            !mailbox::removeFromIndex(store, address, folder, id)) {
            jsonError(res, http::INTERNAL_ERROR, "Could not move the email to trash");
            return;
        }
        sendJson(res, http::OK, "{\"status\":\"deleted\"}");
    });

    server.registerHandler("/api/restore-email", [](const Request& req, Response& res, StoreClient& store) {
        if (!requirePost(req, res)) return;
        std::string username = currentUser(req, store);
        if (username.empty()) {
            jsonError(res, http::UNAUTHORIZED, "Please log in");
            return;
        }

        std::string id = json_get_string(req.getBody(), "id");
        const std::string address = mailAddress(username);
        auto trash = mailbox::readIndex(store, address, "trash");
        bool fromSent = std::find(trash.begin(), trash.end(), "s:" + id) != trash.end();
        if (id.empty() || (!fromSent && std::find(trash.begin(), trash.end(), id) == trash.end())) {
            jsonError(res, http::NOT_FOUND, "Email not in trash");
            return;
        }

        if (!mailbox::addToIndex(store, address, fromSent ? "sent" : "inbox", id) ||
            !mailbox::removeFromIndex(store, address, "trash", fromSent ? "s:" + id : id)) {
            jsonError(res, http::INTERNAL_ERROR, "Could not restore the email");
            return;
        }
        sendJson(res, http::OK, std::string("{\"status\":\"restored\",\"folder\":\"") +
                                (fromSent ? "sent" : "inbox") + "\"}");
    });

    server.registerHandler("/api/delete-permanently", [](const Request& req, Response& res, StoreClient& store) {
        if (!requirePost(req, res)) return;
        std::string username = currentUser(req, store);
        if (username.empty()) {
            jsonError(res, http::UNAUTHORIZED, "Please log in");
            return;
        }

        std::string id = json_get_string(req.getBody(), "id");
        if (id.empty()) {
            jsonError(res, http::BAD_REQUEST, "Missing email id");
            return;
        }
        const std::string address = mailAddress(username);
        if (!mailbox::removeFromIndex(store, address, "trash", id) ||
            !mailbox::removeFromIndex(store, address, "trash", "s:" + id) ||
            !store.del(address, id)) {
            jsonError(res, http::INTERNAL_ERROR, "Could not delete the email");
            return;
        }
        sendJson(res, http::OK, "{\"status\":\"deleted\"}");
    });
}

void serverPing(HttpServer* server) {
    int port = server->getPort();
    // directly use the load balancer port as the gRPC port
    int lb_grpc_port = server->getLoadBalancerPort();

    std::shared_ptr<grpc::Channel> channel = grpc::CreateChannel(
        "localhost:" + std::to_string(lb_grpc_port), 
        grpc::InsecureChannelCredentials());
    std::unique_ptr<LoadBalancerService::Stub> stub = LoadBalancerService::NewStub(channel);

    ServerPingReq request;
    request.set_port(port);

    ServerPingResp response;
    ClientContext context;
    // set a 3-second deadline to avoid long blocking calls
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(3));
    Status status = stub->ServerPing(&context, request, &response);
    if (status.ok()) {
        std::cout << "Server ping received" << std::endl;
    } else {
        std::cout << "Server ping failed: " << status.error_message() << " (Code: " << status.error_code() << ")" << std::endl;
    }
}

void startServerPingThread(HttpServer* server) {
    std::thread pingThread([server]() {
        while (true) {
            serverPing(server);
            std::this_thread::sleep_for(std::chrono::seconds(5));
        }
    });
    pingThread.detach();
}

int main(int argc, char* argv[]) {
    // Default values
    int port = server_const::DEFAULT_PORT;
    std::string coordinatorHost = "localhost";
    int coordinatorPort = 8000;
    std::string serversFile = "servers.txt";
    int load_balancer_port = 9000;
    
    // Parse command line arguments
    static struct option long_options[] = {
        {"port", required_argument, nullptr, 'p'},
        {"coordinator", required_argument, nullptr, 'c'},
        {"load-balancer", no_argument, nullptr, 'b'},
        {"servers", required_argument, nullptr, 's'},
        {"help", no_argument, nullptr, 'h'},
        {nullptr, 0, nullptr, 0}
    };
    
    int option;
    int option_index = 0;
    
    while ((option = getopt_long(argc, argv, "p:c:bs:hl:", long_options, &option_index)) != -1) {
        switch (option) {
            case 'p':
                port = std::atoi(optarg);
                break;
            case 'c': {
                std::string address = optarg;
                parseCoordinatorAddress(address, coordinatorHost, coordinatorPort);
                break;
            }
            case 'b':
                isLoadBalancer = true;
                break;
            case 's':
                serversFile = optarg;
                break;
            case 'h':
                showUsage(argv[0]);
                return 0;
            case 'l':
                load_balancer_port = std::atoi(optarg);
                break;
            case '?':
                // getopt_long already printed an error message
                return 1;
            default:
                return 1;
        }
    }
    
    // Register signal handlers
    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);
    
    // Initialize the real StoreClient
    StoreClient* storeClient = new StoreClient(coordinatorHost, coordinatorPort);
    
    // Initialize store client
    if (!storeClient->init()) {
        std::cerr << "Failed to initialize store client" << std::endl;
        return 1;
    }
    
    if (isLoadBalancer) {
        // Create and start load balancer
        balancer = new LoadBalancer(port, coordinatorHost + ":" + std::to_string(coordinatorPort));
        
        // Add backend servers if specified
        std::ifstream file(serversFile);
        if (file) {
            std::string line;
            while (std::getline(file, line)) {
                // Skip empty lines and comments
                line = trim(line);
                if (line.empty() || line[0] == '#') {
                    continue;
                }
                
                std::string host;
                int port;
                parseCoordinatorAddress(line, host, port);
                
                balancer->addServer(host, port);
            }
        }
        
        if (!balancer->start()) {
            std::cerr << "Failed to start load balancer" << std::endl;
            return 1;
        }
        
        std::cout << "Load balancer started on port " << port << std::endl;
    } else {
        // Create and start HTTP server
        server = new HttpServer(port, coordinatorHost, coordinatorPort);
        
        // Use our custom StoreClient
        server->setStoreClient(storeClient);
        server->setLoadBalancerPort(load_balancer_port);
        
        // Register handlers
        registerHandlers(*server);
        
        if (!server->start()) {
            std::cerr << "Failed to start server" << std::endl;
            return 1;
        }

        startServerPingThread(server);
        
        std::cout << "Server started on port " << port << std::endl;
    }
    
    printf("waitForSignal is called\n");
    // Wait for signal to exit
    waitForSignal();
    printf("waitForSignal is done\n");
    
    // Cleanup
    if (balancer != nullptr) {
        printf("balancer->stop is called\n");
        balancer->stop();
        printf("balancer->stop is done\n");
        delete balancer;
    }
    
    if (server != nullptr) {
        printf("server->stop is called\n");
        server->stop();
        printf("server->stop is done\n");
        delete server;
    }
    
    printf("delete storeClient is called\n");
    // Clean up
    delete storeClient;
    printf("delete storeClient is done\n");
    return 0;
}