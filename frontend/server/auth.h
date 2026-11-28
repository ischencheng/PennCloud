#ifndef AUTH_H
#define AUTH_H

#include <string>
#include "store_client.h"

// Account and session helpers shared by the frontend handlers.
//
// KVS layout:
//   users:<name>     password (pbkdf2$<iterations>$<salt hex>$<hash hex>), uid, email, created
//   sessions:<sid>   username, uid, created (unix seconds)
// uid is random per account, so a session cannot outlive its account even if
// the name is registered again.
namespace auth {

// 1-32 characters from [A-Za-z0-9._-], starting with a letter or digit.
// Usernames become KVS row keys and mail addresses, so nothing else is allowed.
bool isValidUsername(const std::string& username);

// Salted PBKDF2-HMAC-SHA256.
std::string hashPassword(const std::string& password);

// Accepts the hashed format and, for accounts created before hashing was
// added, a plaintext value. needsUpgrade is set for the latter.
bool verifyPassword(const std::string& password, const std::string& stored, bool* needsUpgrade = nullptr);

// Cryptographically random alphanumeric token.
std::string randomToken(size_t length);

enum class SignupResult { OK, TAKEN, ERROR };

// Creates the user atomically (CPUT on the password cell), so two concurrent
// signups for the same name cannot both succeed.
SignupResult createUser(StoreClient& store, const std::string& username, const std::string& password);

// Returns true when the credentials are valid; upgrades legacy passwords.
bool checkLogin(StoreClient& store, const std::string& username, const std::string& password);

std::string createSession(StoreClient& store, const std::string& username);

// Username for a session id, or "" when missing or expired.
std::string sessionUser(StoreClient& store, const std::string& sessionId);

void endSession(StoreClient& store, const std::string& sessionId);

}  // namespace auth

#endif  // AUTH_H
