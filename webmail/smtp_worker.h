#pragma once

#include <memory>
#include <string>
#include <vector>
#include "utils.h"
#include "../frontend/server/store_client.h"

enum smtp_state {
    INIT,
    WAIT_MAIL,
    WAIT_RCPT,
    WAIT_DATA,
    WAIT_EOF,
    QUIT
};

// One SMTP session (RFC 5321 subset: HELO/EHLO, MAIL, RCPT, DATA, RSET,
// NOOP, QUIT). Mail for @penncloud users is stored in the KVS; mail for
// other domains is relayed only for local (trusted) clients.
class SmtpWorker {
public:
    SmtpWorker(ClientArgs args, std::shared_ptr<StoreClient> client) :
        _state(INIT), _client_args(args), _store_client(client) {}
    ~SmtpWorker() {}

    // Runs the session until QUIT or disconnect.
    void run();

    void send_response(const std::string& response);

    std::string handle_helo(bool extended);
    std::string handle_mail_from(const std::string& arg);
    std::string handle_rcpt_to(const std::string& arg);
    std::string handle_data();
    std::string handle_quit();
    std::string handle_rset();
    std::string handle_noop();

    bool is_state_quit();

    bool store_data(const std::string& content);
    bool send_to_remote_smtp(const std::string& recipient, const std::string& sender, const std::string& content);

private:
    smtp_state _state;
    ClientArgs _client_args;
    std::string _sender;
    std::vector<std::string> _local_rcpts;
    std::vector<std::string> _remote_rcpts;
    std::string _buffer;   // received bytes not consumed yet

    std::shared_ptr<StoreClient> _store_client;

    bool read_line(std::string& line);
    void reset_transaction();
};
