#include "smtp_worker.h"
#include "../frontend/server/mailbox.h"
#include "../frontend/server/utils.h"
#include <iostream>
#include <climits>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <resolv.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <arpa/nameser.h>

// DNS 常量
#ifndef C_IN
#define C_IN 1     // Internet 類型的資源記錄
#endif
#ifndef T_MX
#define T_MX 15    // 郵件交換記錄
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define BUFFER_SIZE 4096
#define MAX_EMAIL_SIZE (50 * 1024 * 1024)
#define MAX_LINE_SIZE (1024 * 1024)

extern bool debug_mode;

void SmtpWorker::send_response(const std::string& response) {
    if (debug_mode) std::cerr << "[SMTP] Reply: " << response;
    send(_client_args.client_fd, response.c_str(), response.length(), MSG_NOSIGNAL);
}

// Reads one line (CRLF or bare LF) without its terminator.
bool SmtpWorker::read_line(std::string& line) {
    while (true) {
        size_t eol = _buffer.find('\n');
        if (eol != std::string::npos) {
            line = _buffer.substr(0, eol);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            _buffer.erase(0, eol + 1);
            return true;
        }
        if (_buffer.size() > MAX_LINE_SIZE) return false;
        char data_buf[BUFFER_SIZE];
        ssize_t n = recv(_client_args.client_fd, data_buf, sizeof(data_buf), 0);
        if (n <= 0) return false;
        _buffer.append(data_buf, n);
    }
}

void SmtpWorker::reset_transaction() {
    _sender.clear();
    _local_rcpts.clear();
    _remote_rcpts.clear();
    _state = WAIT_MAIL;
}

// Parses "<addr> [parameters]" and returns the address ("" for "<>").
static bool parse_path(const std::string& arg, std::string& address) {
    std::string s = trim(arg);
    if (s.empty() || s[0] != '<') return false;
    size_t gt = s.find('>');
    if (gt == std::string::npos) return false;
    address = s.substr(1, gt - 1);
    return address.empty() || is_valid_email("<" + address + ">", address);
}

std::string
SmtpWorker::handle_helo(bool extended) {
    reset_transaction();
    if (!extended) return "250 penncloud\r\n";
    return "250-penncloud\r\n"
           "250-8BITMIME\r\n"
           "250 SIZE " + std::to_string(MAX_EMAIL_SIZE) + "\r\n";
}

std::string
SmtpWorker::handle_mail_from(const std::string& arg) {
    if (_state != WAIT_MAIL) {
        return "503 Bad sequence of commands\r\n";
    }
    std::string sender;
    if (!parse_path(arg, sender)) {
        return "501 Syntax error in parameters or arguments\r\n";
    }
    _sender = sender;   // empty for bounces ("<>")
    _local_rcpts.clear();
    _remote_rcpts.clear();
    _state = WAIT_RCPT;
    return "250 OK\r\n";
}

std::string
SmtpWorker::handle_rcpt_to(const std::string& arg) {
    if (_state != WAIT_RCPT) {
        return "503 Bad sequence of commands\r\n";
    }
    std::string recipient;
    if (!parse_path(arg, recipient) || recipient.empty()) {
        return "501 Syntax error in parameters or arguments\r\n";
    }

    if (mailbox::isLocalAddress(recipient)) {
        std::string user = mailbox::localUser(recipient), password;
        switch (_store_client->getValue("users:" + user, "password", password)) {
            case StoreClient::Result::OK:
                break;
            case StoreClient::Result::NOT_FOUND:
                return "550 No such user here\r\n";
            default:
                return "451 Requested action aborted: local error\r\n";
        }
        recipient = user + mailbox::DOMAIN_SUFFIX;
        if (std::find(_local_rcpts.begin(), _local_rcpts.end(), recipient) == _local_rcpts.end()) {
            _local_rcpts.push_back(recipient);
        }
    } else {
        // Relaying for anyone would make this an open relay.
        if (!_client_args.trusted) {
            return "550 Relay access denied\r\n";
        }
        _remote_rcpts.push_back(recipient);
    }
    return "250 OK\r\n";
}

std::string
SmtpWorker::handle_data() {
    if (_state != WAIT_RCPT || (_local_rcpts.empty() && _remote_rcpts.empty())) {
        return "503 Bad sequence of commands\r\n";
    }
    send_response("354 Start mail input; end with <CRLF>.<CRLF>\r\n");

    std::string email_content;
    bool too_large = false;
    std::string line;
    while (true) {
        if (!read_line(line)) {
            _state = QUIT;
            return "451 Requested action aborted: local error\r\n";
        }
        if (line == ".") break;
        // Undo dot-stuffing (RFC 5321 section 4.5.2)
        if (!line.empty() && line[0] == '.') line.erase(0, 1);
        if (too_large) continue;   // keep reading to stay in sync
        email_content += line + "\r\n";
        too_large = email_content.size() > MAX_EMAIL_SIZE;
    }

    if (too_large) {
        reset_transaction();
        return "552 Message too large\r\n";
    }

    bool ok = store_data(email_content);
    reset_transaction();
    if (!ok) {
        return "450 Requested mail action not taken: mailbox unavailable\r\n";
    }
    return "250 OK\r\n";
}

std::string
SmtpWorker::handle_rset() {
    reset_transaction();
    return "250 OK\r\n";
}

std::string
SmtpWorker::handle_noop() {
    return "250 OK\r\n";
}

std::string
SmtpWorker::handle_quit() {
    _state = QUIT;
    return "221 Bye\r\n";
}

bool SmtpWorker::is_state_quit() {
    return (_state==QUIT);
}

void SmtpWorker::run() {
    send_response("220 penncloud SMTP server ready\r\n");

    std::string command;
    while (_state != QUIT && read_line(command)) {
        if (debug_mode) std::cerr << "[SMTP] Command: " << command << std::endl;

        std::string upper = toUpper(command);
        std::string reply;
        if (upper.rfind("HELO", 0) == 0) {
            reply = handle_helo(false);
        } else if (upper.rfind("EHLO", 0) == 0) {
            reply = handle_helo(true);
        } else if (upper.rfind("MAIL FROM:", 0) == 0) {
            reply = _state == INIT ? "503 Send HELO first\r\n" : handle_mail_from(command.substr(10));
        } else if (upper.rfind("RCPT TO:", 0) == 0) {
            reply = handle_rcpt_to(command.substr(8));
        } else if (upper == "DATA") {
            reply = handle_data();
        } else if (upper == "RSET") {
            reply = handle_rset();
        } else if (upper.rfind("NOOP", 0) == 0) {
            reply = handle_noop();
        } else if (upper == "QUIT") {
            reply = handle_quit();
        } else if (upper.rfind("VRFY", 0) == 0) {
            reply = "252 Cannot VRFY user, but will accept message\r\n";
        } else {
            reply = "500 Command not recognized\r\n";
        }
        send_response(reply);
    }
}

bool
SmtpWorker::store_data(const std::string& content) {
    // Deliver to every local recipient before relaying anything
    for (const auto& local_rcpt : _local_rcpts) {
        if (mailbox::deliver(*_store_client, local_rcpt, "inbox", _sender, content).empty()) {
            std::cerr << "Failed to deliver to local user: " << local_rcpt << std::endl;
            return false;
        }
        if (debug_mode) std::cerr << "[SMTP] Delivered to " << local_rcpt << std::endl;
    }

    for (const auto& remote_rcpt : _remote_rcpts) {
        if (!send_to_remote_smtp(remote_rcpt, _sender, content)) {
            std::cerr << "Failed to send to remote user: " << remote_rcpt << std::endl;
            return false;
        }
    }
    return true;
}

bool
SmtpWorker::send_to_remote_smtp(const std::string& recipient, const std::string& sender, const std::string& content) {
    // Extract domain from email
    size_t at_pos = recipient.find('@');
    if (at_pos == std::string::npos) return false;
    std::string domain = recipient.substr(at_pos + 1);

    // Lookup MX record
    unsigned char response[NS_PACKETSZ];
    int len = res_query(domain.c_str(), C_IN, T_MX, response, sizeof(response));
    if (len < 0) {
        std::cerr << "Failed to lookup MX record for domain: " << domain << std::endl;
        return false;
    }

    ns_msg handle;
    if (ns_initparse(response, len, &handle) < 0) return false;

    std::string mx_hostname;
    int mx_pref = INT_MAX;

    for (int i = 0; i < ns_msg_count(handle, ns_s_an); ++i) {
        ns_rr rr;
        if (ns_parserr(&handle, ns_s_an, i, &rr) != 0) continue;
        if (ns_rr_type(rr) != ns_t_mx) continue;

        const u_char* rdata = ns_rr_rdata(rr);
        int preference = (rdata[0] << 8) + rdata[1];

        char mx_host[NS_MAXDNAME];
        if (dn_expand(response, response + len, rdata + 2, mx_host, sizeof(mx_host)) < 0) continue;

        if (preference < mx_pref) {
            mx_pref = preference;
            mx_hostname = mx_host;
        }
    }

    if (mx_hostname.empty()) {
        std::cerr << "No MX record found for domain: " << domain << std::endl;
        return false;
    }

    // @penncloud is not a real domain; outgoing mail uses an address under a
    // domain the relay accepts (SEAS by default, as in the course setup).
    const char* suffix = getenv("PENNCLOUD_RELAY_SENDER_SUFFIX");
    std::string envelope_sender = sender.empty() ? "" : sender + (suffix ? suffix : ".seas.upenn.edu");

    std::string error;
    if (!mailbox::smtpSend(mx_hostname, 25, envelope_sender, {recipient}, content, error)) {
        std::cerr << "[REMOTE SMTP] " << mx_hostname << ": " << error << std::endl;
        return false;
    }
    return true;
}
