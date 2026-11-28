#include "mailbox.h"
#include "utils.h"

#include <algorithm>
#include <functional>
#include <arpa/inet.h>
#include <cctype>
#include <cstring>
#include <ctime>
#include <netdb.h>
#include <regex>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace mailbox {

namespace {

const int CPUT_ATTEMPTS = 20;

bool updateIndex(StoreClient& store, const std::string& address, const std::string& folder,
                 const std::function<bool(std::vector<std::string>&)>& edit) {
    const std::string row = indexRow(address);
    for (int attempt = 0; attempt < CPUT_ATTEMPTS; ++attempt) {
        std::string current;
        if (store.getValue(row, folder, current) == StoreClient::Result::ERROR) return false;
        std::vector<std::string> items = split_hash(current, ',');
        if (!edit(items)) return true;
        if (store.cput(row, folder, current, join_hash(items))) return true;
    }
    return false;
}

// Reads one (possibly multi-line) SMTP reply and returns its code, or 0.
int readReply(int fd, std::string& buffer, std::string& text) {
    text.clear();
    while (true) {
        size_t eol;
        while ((eol = buffer.find("\r\n")) == std::string::npos) {
            char chunk[1024];
            ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
            if (n <= 0) return 0;
            buffer.append(chunk, n);
        }
        std::string line = buffer.substr(0, eol);
        buffer.erase(0, eol + 2);
        text += line + "\n";
        // "250-..." continues, "250 ..." ends the reply
        if (line.size() < 4 || line[3] != '-') {
            try {
                return std::stoi(line.substr(0, 3));
            } catch (...) {
                return 0;
            }
        }
    }
}

bool sendAll(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

}  // namespace

std::string indexRow(const std::string& address) {
    return "index:" + address;
}

std::vector<std::string> readIndex(StoreClient& store, const std::string& address, const std::string& folder) {
    return split_hash(store.get(indexRow(address), folder), ',');
}

bool addToIndex(StoreClient& store, const std::string& address, const std::string& folder, const std::string& entry) {
    return updateIndex(store, address, folder, [&](std::vector<std::string>& items) {
        if (std::find(items.begin(), items.end(), entry) != items.end()) return false;
        items.push_back(entry);
        return true;
    });
}

bool removeFromIndex(StoreClient& store, const std::string& address, const std::string& folder, const std::string& entry) {
    return updateIndex(store, address, folder, [&](std::vector<std::string>& items) {
        auto end = std::remove(items.begin(), items.end(), entry);
        if (end == items.end()) return false;
        items.erase(end, items.end());
        return true;
    });
}

std::string deliver(StoreClient& store, const std::string& address, const std::string& folder,
                    const std::string& sender, const std::string& message) {
    char when[64];
    time_t now = time(nullptr);
    strftime(when, sizeof(when), "%a %b %d %H:%M:%S %Y", localtime(&now));
    std::string stored = "From <" + sender + "> " + when + "\n" + message;
    // The folder is part of the hash: a copy of the same message in inbox and
    // sent (mail to yourself) must not share one cell.
    std::string id = md5(folder + "\n" + stored);
    if (!store.put(address, id, stored) || !addToIndex(store, address, folder, id)) {
        return "";
    }
    return id;
}

bool isLocalAddress(const std::string& address) {
    return address.size() > DOMAIN_SUFFIX.size() &&
           toLower(address.substr(address.size() - DOMAIN_SUFFIX.size())) == DOMAIN_SUFFIX;
}

std::string localUser(const std::string& address) {
    return address.substr(0, address.size() - DOMAIN_SUFFIX.size());
}

bool parseRecipients(const std::string& field, std::vector<std::string>& out, std::string& bad) {
    static const std::regex email(R"([A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+)");
    static const std::regex name(R"([A-Za-z0-9._-]+)");
    out.clear();
    std::string normalized = field;
    std::replace(normalized.begin(), normalized.end(), ';', ',');
    for (const auto& part : split(normalized, ",")) {
        std::string addr = trim(part);
        if (addr.empty()) continue;
        // Accept "Name <addr>"
        size_t lt = addr.find('<'), gt = addr.rfind('>');
        if (lt != std::string::npos && gt != std::string::npos && gt > lt) {
            addr = trim(addr.substr(lt + 1, gt - lt - 1));
        }
        if (std::regex_match(addr, name)) addr += DOMAIN_SUFFIX;
        if (!std::regex_match(addr, email)) {
            bad = addr;
            return false;
        }
        if (std::find(out.begin(), out.end(), addr) == out.end()) out.push_back(addr);
    }
    if (out.empty()) {
        bad = field;
        return false;
    }
    return true;
}

std::string toCrlf(const std::string& text) {
    std::string out;
    out.reserve(text.size() + text.size() / 32);
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r')) out += '\r';
        out += text[i];
    }
    return out;
}

std::string dotStuff(const std::string& crlfText) {
    std::string out;
    out.reserve(crlfText.size() + 16);
    bool lineStart = true;
    for (size_t i = 0; i < crlfText.size(); ++i) {
        if (lineStart && crlfText[i] == '.') out += '.';
        out += crlfText[i];
        lineStart = crlfText[i] == '\n';
    }
    return out;
}

std::string buildMessage(const std::string& from, const std::vector<std::string>& to,
                         const std::string& subject, const std::string& body) {
    char date[64];
    time_t now = time(nullptr);
    strftime(date, sizeof(date), "%a, %d %b %Y %H:%M:%S %z", localtime(&now));

    // Non-ASCII subjects are sent as an RFC 2047 encoded word.
    bool ascii = std::all_of(subject.begin(), subject.end(), [](unsigned char c) { return c < 0x80; });
    std::string subjectHeader = ascii ? subject : "=?UTF-8?B?" + base64Encode(subject) + "?=";
    // No line breaks in a header value
    subjectHeader.erase(std::remove_if(subjectHeader.begin(), subjectHeader.end(),
                                       [](char c) { return c == '\r' || c == '\n'; }),
                        subjectHeader.end());

    std::string message;
    message += "From: " + from + "\r\n";
    message += "To: " + join_hash(to, ',') + "\r\n";
    message += std::string("Date: ") + date + "\r\n";
    message += "Subject: " + subjectHeader + "\r\n";
    message += "MIME-Version: 1.0\r\n";
    message += "Content-Type: text/plain; charset=UTF-8\r\n";
    message += "Content-Transfer-Encoding: 8bit\r\n";
    message += "\r\n";
    message += toCrlf(body);
    return message;
}

bool smtpSend(const std::string& host, int port, const std::string& from,
              const std::vector<std::string>& to, const std::string& message, std::string& error) {
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* addr = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &addr) != 0 || !addr) {
        error = "Mail server address could not be resolved";
        return false;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    bool connected = fd >= 0 && connect(fd, addr->ai_addr, addr->ai_addrlen) == 0;
    freeaddrinfo(addr);
    if (!connected) {
        if (fd >= 0) close(fd);
        error = "Mail server is not reachable";
        return false;
    }
    struct timeval tv{30, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::string buffer, reply;
    auto command = [&](const std::string& line, int expected) {
        if (!line.empty() && !sendAll(fd, line + "\r\n")) return false;
        int code = readReply(fd, buffer, reply);
        if (code != expected) {
            error = reply.empty() ? "Mail server closed the connection" : trim(reply);
            return false;
        }
        return true;
    };

    bool ok = command("", 220) &&
              command("HELO penncloud", 250) &&
              command("MAIL FROM:<" + from + ">", 250);
    for (size_t i = 0; ok && i < to.size(); ++i) {
        ok = command("RCPT TO:<" + to[i] + ">", 250);
        if (!ok) error = to[i] + ": " + error;
    }
    ok = ok && command("DATA", 354);
    if (ok) {
        std::string data = dotStuff(message);
        if (data.size() < 2 || data.compare(data.size() - 2, 2, "\r\n") != 0) data += "\r\n";
        ok = command(data + ".", 250);
    }
    sendAll(fd, "QUIT\r\n");
    close(fd);
    return ok;
}

}  // namespace mailbox
