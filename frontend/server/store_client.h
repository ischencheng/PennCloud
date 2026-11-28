#ifndef STORE_CLIENT_H
#define STORE_CLIENT_H

#include <string>
#include <vector>
#include <unordered_map>
#include <mutex>

// StoreClient class for interacting with the backend key-value store.
//
// Rows are mapped to their replica list by the coordinator (cached here).
// Writes go to the first replica (the primary). Reads try the replicas in
// order, so they keep working while a failed primary is being replaced.
class StoreClient {
public:
    enum class Result { OK, NOT_FOUND, CONFLICT, ERROR };

    // Constructor
    StoreClient(const std::string& coordinatorHost, int coordinatorPort);

    // Destructor
    ~StoreClient();

    // Initialize the connection to the coordinator
    bool init();

    // PUT operation: Store a value in the key-value store
    bool put(const std::string& row, const std::string& col, const std::string& value);

    // GET operation: Retrieve a value; "" when missing or on error
    std::string get(const std::string& row, const std::string& col);

    // GET that tells a missing cell apart from a backend failure
    Result getValue(const std::string& row, const std::string& col, std::string& value);

    // CPUT operation: store newValue only if the current value equals
    // expectedValue. An empty expectedValue also matches a missing cell.
    bool cput(const std::string& row, const std::string& col,
             const std::string& expectedValue, const std::string& newValue);

    // DELETE operation: Delete a value (deleting a missing cell succeeds)
    bool del(const std::string& row, const std::string& col);

private:
    // Coordinator information
    std::string coordinatorHost_;
    int coordinatorPort_;

    // Cache of row -> replica addresses (primary first)
    std::unordered_map<std::string, std::vector<std::string>> replicaCache_;

    // Mutex for thread safety
    std::mutex mutex_;

    struct HttpReply {
        int status = 0;          // 0 when the server could not be reached
        std::string body;
    };

    std::vector<std::string> getReplicasForRow(const std::string& row);
    void forgetRow(const std::string& row);

    // Sends one write (PUT/CPUT/DELETE) to the row's primary, refreshing the
    // replica list and backing off while the cluster fails over.
    Result write(const std::string& op, const std::string& row, const std::string& col,
                 const std::string& extraQuery, const std::string& body);

    HttpReply request(const std::string& server, const std::string& method,
                      const std::string& target, const std::string& body);

    // Connect to a backend server and send a raw command
    std::string sendCommand(const std::string& server, const std::string& command);
};

#endif // STORE_CLIENT_H
