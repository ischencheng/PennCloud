#ifndef MAILBOX_H
#define MAILBOX_H

#include <string>
#include <vector>
#include "store_client.h"

// Webmail storage shared by the frontend and the SMTP server.
//
// KVS layout for user@penncloud:
//   <user>@penncloud         <hash>               stored message
//   index:<user>@penncloud   inbox, sent, trash   comma-separated hashes, oldest first
// Trash entries from the sent folder are prefixed with "s:" so a restore puts
// them back where they came from.
namespace mailbox {

const std::string DOMAIN_SUFFIX = "@penncloud";

std::string indexRow(const std::string& address);

std::vector<std::string> readIndex(StoreClient& store, const std::string& address, const std::string& folder);

// Atomic (CPUT) list updates; entries already present are not duplicated.
bool addToIndex(StoreClient& store, const std::string& address, const std::string& folder, const std::string& entry);
bool removeFromIndex(StoreClient& store, const std::string& address, const std::string& folder, const std::string& entry);

// Stores a message under address and lists it in folder. Returns its id.
std::string deliver(StoreClient& store, const std::string& address, const std::string& folder,
                    const std::string& sender, const std::string& message);

// Splits "a, b; c" into addresses; a bare name gets @penncloud appended.
// Returns false with the offending entry in bad when one is malformed.
bool parseRecipients(const std::string& field, std::vector<std::string>& out, std::string& bad);

bool isLocalAddress(const std::string& address);
std::string localUser(const std::string& address);

// RFC 5322 message with CRLF line endings (not dot-stuffed).
std::string buildMessage(const std::string& from, const std::vector<std::string>& to,
                         const std::string& subject, const std::string& body);

// Converts bare LF to CRLF.
std::string toCrlf(const std::string& text);

// Doubles a leading '.' on every line, as SMTP DATA requires.
std::string dotStuff(const std::string& crlfText);

// Sends one message through an SMTP server. On failure error holds the reason.
bool smtpSend(const std::string& host, int port, const std::string& from,
              const std::vector<std::string>& to, const std::string& message, std::string& error);

}  // namespace mailbox

#endif  // MAILBOX_H
