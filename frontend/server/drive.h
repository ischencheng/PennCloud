#ifndef DRIVE_H
#define DRIVE_H

#include <functional>
#include <string>
#include <vector>
#include "store_client.h"

// Storage service on top of the KVS.
//
// KVS layout (paths always start with '/', root is "/"):
//   files:<user>:folder:<path>        files, folders   comma-separated child names
//   files:<user>:file:<path>/<name>   size, type, date, is_chunked, num_chunks,
//                                     chunk_size, chunk_base_key
//   <chunk_base_key>:chunk:<i>        data             file bytes, CHUNK_SIZE_BYTES each
//   usage:<user>                      storage          total bytes stored
//
// New uploads store their chunks under a random blob key, so renaming or
// moving only rewrites metadata and never aliases another file's data.
// A file or folder exists only if it is listed in its parent folder.
namespace drive {

enum class Status { OK, BAD_NAME, NOT_FOUND, EXISTS, NO_SPACE, INVALID_MOVE, BACKEND_ERROR };

// Human-readable message for a status
std::string message(Status status);

// Names may not be empty, "." or "..", longer than 255 bytes, or contain
// control characters or any of \ / : * ? " < > | ,
bool isValidName(const std::string& name);

// Canonical form of a path ("/a/b", root "/"), or "" when a component is invalid.
std::string normalizePath(const std::string& path);
std::string joinPath(const std::string& dir, const std::string& name);

struct FileEntry {
    std::string name;
    long long size = 0;
    std::string type;
    std::string date;
};

class Drive {
public:
    Drive(StoreClient& store, const std::string& user);

    bool folderExists(const std::string& path);
    std::vector<std::string> listFolders(const std::string& path);
    std::vector<FileEntry> listFiles(const std::string& path);
    long long usage();

    Status upload(const std::string& dir, const std::string& name, const std::string& content);
    Status download(const std::string& dir, const std::string& name, std::string& content, std::string& type);
    Status removeFile(const std::string& dir, const std::string& name);
    Status renameFile(const std::string& dir, const std::string& from, const std::string& to);
    Status moveFile(const std::string& src, const std::string& name, const std::string& dst);

    Status createFolder(const std::string& dir, const std::string& name);
    Status removeFolder(const std::string& dir, const std::string& name);
    Status renameFolder(const std::string& dir, const std::string& from, const std::string& to);
    Status moveFolder(const std::string& src, const std::string& name, const std::string& dst);

    // Deletes every file, folder and the usage counter (account deletion).
    void removeEverything();

private:
    struct Meta {
        long long size = 0;
        std::string type;
        std::string date;
        bool chunked = false;
        long long numChunks = 0;
        long long chunkSize = 0;
        std::string baseKey;
        std::string legacyContent;   // files stored before chunking existed
    };

    StoreClient& store_;
    std::string user_;

    std::string folderKey(const std::string& path) const;
    std::string fileKey(const std::string& dir, const std::string& name) const;

    std::vector<std::string> readList(const std::string& key, const std::string& col);
    // Applies edit to the list atomically (CPUT retry loop). edit returns
    // false to leave the list unchanged.
    bool updateList(const std::string& key, const std::string& col,
                    const std::function<bool(std::vector<std::string>&)>& edit);
    bool listContains(const std::string& key, const std::string& col, const std::string& name);
    bool fileListed(const std::string& dir, const std::string& name);
    bool folderListed(const std::string& dir, const std::string& name);
    bool nameTaken(const std::string& dir, const std::string& name);

    bool readMeta(const std::string& key, Meta& meta);
    bool writeMeta(const std::string& key, const Meta& meta);
    void deleteMeta(const std::string& key);
    void deleteData(const Meta& meta);
    bool moveMeta(const std::string& from, const std::string& to);

    bool addUsage(long long delta);
    void relocateTree(const std::string& from, const std::string& to);
    void removeTree(const std::string& path);
};

}  // namespace drive

#endif  // DRIVE_H
