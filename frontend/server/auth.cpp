#include "auth.h"
#include "constants.h"
#include "utils.h"

#include <ctime>
#include <cctype>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

namespace auth {

namespace {

const int PBKDF2_ITERATIONS = 60000;
const size_t SALT_BYTES = 16;
const size_t HASH_BYTES = 32;

std::string toHexStr(const unsigned char* data, size_t len) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 0x0f]);
    }
    return out;
}

bool fromHexStr(const std::string& hex, std::string& out) {
    if (hex.size() % 2 != 0) return false;
    out.clear();
    for (size_t i = 0; i < hex.size(); i += 2) {
        int hi = std::isxdigit((unsigned char)hex[i]) ? std::stoi(hex.substr(i, 1), nullptr, 16) : -1;
        int lo = std::isxdigit((unsigned char)hex[i + 1]) ? std::stoi(hex.substr(i + 1, 1), nullptr, 16) : -1;
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

std::string derive(const std::string& password, const std::string& salt, int iterations) {
    unsigned char out[HASH_BYTES];
    PKCS5_PBKDF2_HMAC(password.data(), password.size(),
                      reinterpret_cast<const unsigned char*>(salt.data()), salt.size(),
                      iterations, EVP_sha256(), sizeof(out), out);
    return std::string(reinterpret_cast<char*>(out), sizeof(out));
}

bool constantTimeEquals(const std::string& a, const std::string& b) {
    return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

std::string userRow(const std::string& username) {
    return "users:" + username;
}

}  // namespace

bool isValidUsername(const std::string& username) {
    if (username.empty() || username.size() > 32) return false;
    if (!std::isalnum(static_cast<unsigned char>(username[0]))) return false;
    for (unsigned char c : username) {
        if (!std::isalnum(c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

std::string randomToken(size_t length) {
    static const char alphabet[] =
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    std::string token;
    token.reserve(length);
    unsigned char buf[64];
    while (token.size() < length) {
        if (RAND_bytes(buf, sizeof(buf)) != 1) {
            // Fall back to the non-cryptographic generator rather than fail.
            return generateRandomId(length);
        }
        for (unsigned char b : buf) {
            // 248 = 4 * 62: reject the tail to keep the distribution uniform
            if (b < 248 && token.size() < length) token.push_back(alphabet[b % 62]);
        }
    }
    return token;
}

std::string hashPassword(const std::string& password) {
    unsigned char salt[SALT_BYTES];
    if (RAND_bytes(salt, sizeof(salt)) != 1) {
        std::string fallback = generateRandomId(SALT_BYTES);
        std::copy(fallback.begin(), fallback.end(), salt);
    }
    std::string saltStr(reinterpret_cast<char*>(salt), sizeof(salt));
    std::string hash = derive(password, saltStr, PBKDF2_ITERATIONS);
    return "pbkdf2$" + std::to_string(PBKDF2_ITERATIONS) + "$" +
           toHexStr(salt, sizeof(salt)) + "$" +
           toHexStr(reinterpret_cast<const unsigned char*>(hash.data()), hash.size());
}

bool verifyPassword(const std::string& password, const std::string& stored, bool* needsUpgrade) {
    if (needsUpgrade) *needsUpgrade = false;
    if (stored.empty()) return false;

    if (stored.rfind("pbkdf2$", 0) != 0) {
        // Account created before passwords were hashed.
        bool ok = constantTimeEquals(password, stored);
        if (ok && needsUpgrade) *needsUpgrade = true;
        return ok;
    }

    std::vector<std::string> parts = split(stored, "$");
    if (parts.size() != 4) return false;
    int iterations = 0;
    try {
        iterations = std::stoi(parts[1]);
    } catch (...) {
        return false;
    }
    std::string salt, expected;
    if (iterations <= 0 || !fromHexStr(parts[2], salt) || !fromHexStr(parts[3], expected)) {
        return false;
    }
    return constantTimeEquals(derive(password, salt, iterations), expected);
}

SignupResult createUser(StoreClient& store, const std::string& username, const std::string& password) {
    const std::string row = userRow(username);
    std::string existing;
    StoreClient::Result found = store.getValue(row, "password", existing);
    if (found == StoreClient::Result::OK) return SignupResult::TAKEN;
    if (found == StoreClient::Result::ERROR) return SignupResult::ERROR;

    // Empty expected value: succeeds only while the cell does not exist.
    if (!store.cput(row, "password", "", hashPassword(password))) {
        return store.getValue(row, "password", existing) == StoreClient::Result::OK
            ? SignupResult::TAKEN : SignupResult::ERROR;
    }
    store.put(row, "uid", randomToken(16));
    store.put(row, "created", std::to_string(time(nullptr)));
    store.put(row, "email", username + "@penncloud");
    return SignupResult::OK;
}

bool checkLogin(StoreClient& store, const std::string& username, const std::string& password) {
    if (!isValidUsername(username)) return false;
    std::string stored;
    if (store.getValue(userRow(username), "password", stored) != StoreClient::Result::OK) {
        return false;
    }
    bool upgrade = false;
    if (!verifyPassword(password, stored, &upgrade)) return false;
    if (upgrade) {
        // Swap the plaintext for a hash; skip if it changed meanwhile.
        store.cput(userRow(username), "password", stored, hashPassword(password));
    }
    return true;
}

std::string createSession(StoreClient& store, const std::string& username) {
    std::string sid = randomToken(32);
    const std::string row = "sessions:" + sid;
    // Accounts from before uids existed have none; their sessions store "".
    std::string uid = store.get(userRow(username), "uid");
    // Write "username" last: a session only counts once it exists.
    if (!store.put(row, "created", std::to_string(time(nullptr))) ||
        !store.put(row, "uid", uid) ||
        !store.put(row, "username", username)) {
        return "";
    }
    return sid;
}

std::string sessionUser(StoreClient& store, const std::string& sessionId) {
    if (sessionId.empty() || sessionId.size() > 64) return "";
    for (unsigned char c : sessionId) {
        if (!std::isalnum(c)) return "";
    }
    const std::string row = "sessions:" + sessionId;
    std::string username = store.get(row, "username");
    if (username.empty()) return "";

    long long created = 0;
    try {
        created = std::stoll(store.get(row, "created"));
    } catch (...) {
        created = 0;
    }
    if (created <= 0 || time(nullptr) - created > COOKIE_MAX_AGE) {
        endSession(store, sessionId);
        return "";
    }
    // Sessions of a deleted account must not carry over to a new account
    // registered under the same name. A backend error keeps the session.
    std::string sessionUid = store.get(row, "uid");
    std::string accountUid, accountCreated;
    StoreClient::Result uidResult = store.getValue(userRow(username), "uid", accountUid);
    bool gone = store.getValue(userRow(username), "created", accountCreated) == StoreClient::Result::NOT_FOUND;
    if (gone || (uidResult == StoreClient::Result::OK && accountUid != sessionUid) ||
        (uidResult == StoreClient::Result::NOT_FOUND && !sessionUid.empty())) {
        endSession(store, sessionId);
        return "";
    }
    return username;
}

void endSession(StoreClient& store, const std::string& sessionId) {
    if (sessionId.empty()) return;
    const std::string row = "sessions:" + sessionId;
    store.del(row, "username");
    store.del(row, "uid");
    store.del(row, "created");
}

}  // namespace auth
