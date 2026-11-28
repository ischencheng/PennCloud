#include "drive.h"
#include "auth.h"
#include "constants.h"
#include "utils.h"

#include <algorithm>
#include <iostream>

namespace drive {

namespace {

const int CPUT_ATTEMPTS = 20;

std::string joinList(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) {
        if (!out.empty()) out += ",";
        out += item;
    }
    return out;
}

std::vector<std::string> splitList(const std::string& value) {
    std::vector<std::string> out;
    for (const auto& item : split(value, ",")) {
        if (!item.empty()) out.push_back(item);
    }
    return out;
}

long long toNumber(const std::string& s) {
    try {
        return s.empty() ? 0 : std::stoll(s);
    } catch (...) {
        return 0;
    }
}

}  // namespace

std::string message(Status status) {
    switch (status) {
        case Status::OK:            return "Done";
        case Status::BAD_NAME:      return "Names cannot be empty or contain \\ / : * ? \" < > | ,";
        case Status::NOT_FOUND:     return "File or folder not found";
        case Status::EXISTS:        return "An item with that name already exists";
        case Status::NO_SPACE:      return "Not enough storage space left";
        case Status::INVALID_MOVE:  return "A folder cannot be moved into itself";
        case Status::BACKEND_ERROR: return "Storage is temporarily unavailable, please try again";
    }
    return "Unknown error";
}

bool isValidName(const std::string& name) {
    if (name.empty() || name.size() > 255 || name == "." || name == "..") return false;
    static const std::string forbidden = "\\/:*?\"<>|,";
    for (unsigned char c : name) {
        if (c < 0x20 || c == 0x7f || forbidden.find(c) != std::string::npos) return false;
    }
    return true;
}

std::string normalizePath(const std::string& path) {
    std::string out;
    for (const auto& part : split(path, "/")) {
        if (part.empty()) continue;
        if (!isValidName(part)) return "";
        out += "/" + part;
    }
    return out.empty() ? "/" : out;
}

std::string joinPath(const std::string& dir, const std::string& name) {
    return dir == "/" ? "/" + name : dir + "/" + name;
}

Drive::Drive(StoreClient& store, const std::string& user) : store_(store), user_(user) {}

std::string Drive::folderKey(const std::string& path) const {
    return "files:" + user_ + ":folder:" + path;
}

std::string Drive::fileKey(const std::string& dir, const std::string& name) const {
    return "files:" + user_ + ":file:" + joinPath(dir, name);
}

// ---------------------------------------------------------------------------
// Folder lists
// ---------------------------------------------------------------------------

std::vector<std::string> Drive::readList(const std::string& key, const std::string& col) {
    return splitList(store_.get(key, col));
}

bool Drive::updateList(const std::string& key, const std::string& col,
                       const std::function<bool(std::vector<std::string>&)>& edit) {
    for (int attempt = 0; attempt < CPUT_ATTEMPTS; ++attempt) {
        std::string current;
        StoreClient::Result r = store_.getValue(key, col, current);
        if (r == StoreClient::Result::ERROR) return false;
        std::vector<std::string> items = splitList(current);
        if (!edit(items)) return true;
        // On a race another writer changed the list first: re-read and retry.
        if (store_.cput(key, col, current, joinList(items))) return true;
    }
    return false;
}

bool Drive::listContains(const std::string& key, const std::string& col, const std::string& name) {
    auto items = readList(key, col);
    return std::find(items.begin(), items.end(), name) != items.end();
}

bool Drive::fileListed(const std::string& dir, const std::string& name) {
    return listContains(folderKey(dir), "files", name);
}

bool Drive::folderListed(const std::string& dir, const std::string& name) {
    return listContains(folderKey(dir), "folders", name);
}

bool Drive::nameTaken(const std::string& dir, const std::string& name) {
    return fileListed(dir, name) || folderListed(dir, name);
}

bool Drive::folderExists(const std::string& path) {
    if (path.empty()) return false;
    std::string dir = "/";
    for (const auto& part : split(path, "/")) {
        if (part.empty()) continue;
        if (!folderListed(dir, part)) return false;
        dir = joinPath(dir, part);
    }
    return true;
}

std::vector<std::string> Drive::listFolders(const std::string& path) {
    return readList(folderKey(path), "folders");
}

std::vector<FileEntry> Drive::listFiles(const std::string& path) {
    std::vector<FileEntry> out;
    for (const auto& name : readList(folderKey(path), "files")) {
        Meta meta;
        FileEntry entry;
        entry.name = name;
        if (readMeta(fileKey(path, name), meta)) {
            entry.size = meta.size;
            entry.type = meta.type;
            entry.date = meta.date;
        }
        out.push_back(entry);
    }
    return out;
}

// ---------------------------------------------------------------------------
// File metadata
// ---------------------------------------------------------------------------

bool Drive::readMeta(const std::string& key, Meta& meta) {
    std::string size;
    if (store_.getValue(key, "size", size) != StoreClient::Result::OK) return false;
    meta = Meta();
    meta.size = toNumber(size);
    meta.type = store_.get(key, "type");
    meta.date = store_.get(key, "date");
    meta.chunked = store_.get(key, "is_chunked") == "true";
    if (meta.chunked) {
        meta.numChunks = toNumber(store_.get(key, "num_chunks"));
        meta.chunkSize = toNumber(store_.get(key, "chunk_size"));
        meta.baseKey = store_.get(key, "chunk_base_key");
        // Files uploaded before chunk_base_key existed keep chunks under their key
        if (meta.baseKey.empty()) meta.baseKey = key;
    } else {
        meta.legacyContent = store_.get(key, "content");
    }
    return true;
}

bool Drive::writeMeta(const std::string& key, const Meta& meta) {
    bool ok = store_.put(key, "type", meta.type) && store_.put(key, "date", meta.date);
    if (meta.chunked) {
        ok = ok && store_.put(key, "is_chunked", "true")
                && store_.put(key, "num_chunks", std::to_string(meta.numChunks))
                && store_.put(key, "chunk_size", std::to_string(meta.chunkSize))
                && store_.put(key, "chunk_base_key", meta.baseKey);
    } else {
        ok = ok && store_.del(key, "is_chunked") && store_.put(key, "content", meta.legacyContent);
    }
    // "size" marks the metadata as complete, so it is written last.
    return ok && store_.put(key, "size", std::to_string(meta.size));
}

void Drive::deleteMeta(const std::string& key) {
    for (const char* col : {"size", "type", "date", "is_chunked", "num_chunks",
                            "chunk_size", "chunk_base_key", "content"}) {
        store_.del(key, col);
    }
}

void Drive::deleteData(const Meta& meta) {
    if (!meta.chunked) return;   // legacy content lives in the metadata row
    for (long long i = 0; i < meta.numChunks; ++i) {
        store_.del(meta.baseKey + ":chunk:" + std::to_string(i), "data");
    }
}

bool Drive::moveMeta(const std::string& from, const std::string& to) {
    Meta meta;
    if (!readMeta(from, meta)) return false;
    if (!writeMeta(to, meta)) return false;
    deleteMeta(from);
    return true;
}

bool Drive::addUsage(long long delta) {
    const std::string row = "usage:" + user_;
    for (int attempt = 0; attempt < CPUT_ATTEMPTS; ++attempt) {
        std::string current;
        if (store_.getValue(row, "storage", current) == StoreClient::Result::ERROR) return false;
        long long next = std::max(0LL, toNumber(current) + delta);
        if (store_.cput(row, "storage", current, std::to_string(next))) return true;
    }
    return false;
}

long long Drive::usage() {
    return toNumber(store_.get("usage:" + user_, "storage"));
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------

Status Drive::upload(const std::string& dir, const std::string& name, const std::string& content) {
    if (!isValidName(name)) return Status::BAD_NAME;
    if (!folderExists(dir)) return Status::NOT_FOUND;
    if (folderListed(dir, name)) return Status::EXISTS;

    const std::string key = fileKey(dir, name);
    // Only a listed file is replaced; unlisted metadata is a leftover from
    // the old rename code and may share chunks with a live file.
    Meta old;
    bool replacing = fileListed(dir, name) && readMeta(key, old);

    long long size = static_cast<long long>(content.size());
    if (usage() - (replacing ? old.size : 0) + size > STORAGE_TOTAL_BYTES) {
        return Status::NO_SPACE;
    }

    Meta meta;
    meta.size = size;
    meta.type = getMimeType(name);
    meta.date = getCurrentTimeStr();
    meta.chunked = true;
    meta.chunkSize = CHUNK_SIZE_BYTES;
    meta.numChunks = (size + meta.chunkSize - 1) / meta.chunkSize;
    meta.baseKey = "blobs:" + user_ + ":" + auth::randomToken(16);

    for (long long i = 0; i < meta.numChunks; ++i) {
        size_t offset = static_cast<size_t>(i * meta.chunkSize);
        if (!store_.put(meta.baseKey + ":chunk:" + std::to_string(i), "data",
                        content.substr(offset, meta.chunkSize))) {
            meta.numChunks = i;   // only clean up what was written
            deleteData(meta);
            return Status::BACKEND_ERROR;
        }
    }

    if (!writeMeta(key, meta) ||
        !updateList(folderKey(dir), "files", [&](std::vector<std::string>& files) {
            if (std::find(files.begin(), files.end(), name) != files.end()) return false;
            files.push_back(name);
            return true;
        })) {
        deleteData(meta);
        return Status::BACKEND_ERROR;
    }

    if (replacing) deleteData(old);
    addUsage(size - (replacing ? old.size : 0));
    return Status::OK;
}

Status Drive::download(const std::string& dir, const std::string& name, std::string& content, std::string& type) {
    Meta meta;
    if (!fileListed(dir, name) || !readMeta(fileKey(dir, name), meta)) return Status::NOT_FOUND;
    type = meta.type.empty() ? getMimeType(name) : meta.type;

    if (!meta.chunked) {
        content = meta.legacyContent;
        return Status::OK;
    }

    content.clear();
    content.reserve(static_cast<size_t>(meta.size));
    for (long long i = 0; i < meta.numChunks; ++i) {
        std::string chunk;
        if (store_.getValue(meta.baseKey + ":chunk:" + std::to_string(i), "data", chunk) != StoreClient::Result::OK) {
            std::cerr << "[drive] missing chunk " << i << " of " << meta.baseKey << std::endl;
            return Status::BACKEND_ERROR;
        }
        content += chunk;
    }
    if (static_cast<long long>(content.size()) != meta.size) {
        std::cerr << "[drive] size mismatch for " << meta.baseKey << std::endl;
        return Status::BACKEND_ERROR;
    }
    return Status::OK;
}

Status Drive::removeFile(const std::string& dir, const std::string& name) {
    Meta meta;
    const std::string key = fileKey(dir, name);
    if (!fileListed(dir, name) || !readMeta(key, meta)) return Status::NOT_FOUND;

    if (!updateList(folderKey(dir), "files", [&](std::vector<std::string>& files) {
            files.erase(std::remove(files.begin(), files.end(), name), files.end());
            return true;
        })) {
        return Status::BACKEND_ERROR;
    }
    deleteMeta(key);
    deleteData(meta);
    addUsage(-meta.size);
    return Status::OK;
}

Status Drive::renameFile(const std::string& dir, const std::string& from, const std::string& to) {
    if (!isValidName(to)) return Status::BAD_NAME;
    if (!fileListed(dir, from)) return Status::NOT_FOUND;
    if (from == to) return Status::OK;
    if (nameTaken(dir, to)) return Status::EXISTS;

    Meta meta;
    if (!readMeta(fileKey(dir, from), meta)) return Status::NOT_FOUND;
    meta.type = getMimeType(to);
    if (!writeMeta(fileKey(dir, to), meta)) return Status::BACKEND_ERROR;

    if (!updateList(folderKey(dir), "files", [&](std::vector<std::string>& files) {
            std::replace(files.begin(), files.end(), from, to);
            return true;
        })) {
        deleteMeta(fileKey(dir, to));
        return Status::BACKEND_ERROR;
    }
    deleteMeta(fileKey(dir, from));
    return Status::OK;
}

Status Drive::moveFile(const std::string& src, const std::string& name, const std::string& dst) {
    if (!fileListed(src, name)) return Status::NOT_FOUND;
    if (src == dst) return Status::OK;
    if (!folderExists(dst)) return Status::NOT_FOUND;
    if (nameTaken(dst, name)) return Status::EXISTS;

    Meta meta;
    if (!readMeta(fileKey(src, name), meta) || !writeMeta(fileKey(dst, name), meta)) {
        return Status::BACKEND_ERROR;
    }
    bool listed = updateList(folderKey(dst), "files", [&](std::vector<std::string>& files) {
        files.push_back(name);
        return true;
    });
    if (!listed) {
        deleteMeta(fileKey(dst, name));
        return Status::BACKEND_ERROR;
    }
    updateList(folderKey(src), "files", [&](std::vector<std::string>& files) {
        files.erase(std::remove(files.begin(), files.end(), name), files.end());
        return true;
    });
    deleteMeta(fileKey(src, name));
    return Status::OK;
}

// ---------------------------------------------------------------------------
// Folders
// ---------------------------------------------------------------------------

Status Drive::createFolder(const std::string& dir, const std::string& name) {
    if (!isValidName(name)) return Status::BAD_NAME;
    if (!folderExists(dir)) return Status::NOT_FOUND;
    if (nameTaken(dir, name)) return Status::EXISTS;

    // Start empty even if an old record was left at this path.
    const std::string key = folderKey(joinPath(dir, name));
    if (!store_.put(key, "files", "") || !store_.put(key, "folders", "")) {
        return Status::BACKEND_ERROR;
    }
    bool added = false;
    bool ok = updateList(folderKey(dir), "folders", [&](std::vector<std::string>& folders) {
        if (std::find(folders.begin(), folders.end(), name) != folders.end()) return false;
        folders.push_back(name);
        added = true;
        return true;
    });
    if (!ok) return Status::BACKEND_ERROR;
    return added ? Status::OK : Status::EXISTS;
}

void Drive::removeTree(const std::string& path) {
    const std::string key = folderKey(path);
    for (const auto& file : readList(key, "files")) {
        Meta meta;
        if (readMeta(fileKey(path, file), meta)) {
            deleteMeta(fileKey(path, file));
            deleteData(meta);
            addUsage(-meta.size);
        }
    }
    for (const auto& sub : readList(key, "folders")) {
        removeTree(joinPath(path, sub));
    }
    store_.del(key, "files");
    store_.del(key, "folders");
}

Status Drive::removeFolder(const std::string& dir, const std::string& name) {
    if (!folderListed(dir, name)) return Status::NOT_FOUND;
    if (!updateList(folderKey(dir), "folders", [&](std::vector<std::string>& folders) {
            folders.erase(std::remove(folders.begin(), folders.end(), name), folders.end());
            return true;
        })) {
        return Status::BACKEND_ERROR;
    }
    removeTree(joinPath(dir, name));
    return Status::OK;
}

// Moves a folder's whole subtree to a new path. Only metadata is rewritten;
// chunk data stays where it is.
void Drive::relocateTree(const std::string& from, const std::string& to) {
    const std::string srcKey = folderKey(from);
    const std::string dstKey = folderKey(to);
    std::vector<std::string> files = readList(srcKey, "files");
    std::vector<std::string> folders = readList(srcKey, "folders");

    store_.put(dstKey, "files", joinList(files));
    store_.put(dstKey, "folders", joinList(folders));
    for (const auto& file : files) {
        moveMeta(fileKey(from, file), fileKey(to, file));
    }
    for (const auto& sub : folders) {
        relocateTree(joinPath(from, sub), joinPath(to, sub));
    }
    store_.del(srcKey, "files");
    store_.del(srcKey, "folders");
}

Status Drive::renameFolder(const std::string& dir, const std::string& from, const std::string& to) {
    if (!isValidName(to)) return Status::BAD_NAME;
    if (!folderListed(dir, from)) return Status::NOT_FOUND;
    if (from == to) return Status::OK;
    if (nameTaken(dir, to)) return Status::EXISTS;

    relocateTree(joinPath(dir, from), joinPath(dir, to));
    bool ok = updateList(folderKey(dir), "folders", [&](std::vector<std::string>& folders) {
        std::replace(folders.begin(), folders.end(), from, to);
        return true;
    });
    return ok ? Status::OK : Status::BACKEND_ERROR;
}

Status Drive::moveFolder(const std::string& src, const std::string& name, const std::string& dst) {
    if (!folderListed(src, name)) return Status::NOT_FOUND;
    const std::string from = joinPath(src, name);
    if (dst == from || dst.rfind(from + "/", 0) == 0) return Status::INVALID_MOVE;
    if (src == dst) return Status::OK;
    if (!folderExists(dst)) return Status::NOT_FOUND;
    if (nameTaken(dst, name)) return Status::EXISTS;

    relocateTree(from, joinPath(dst, name));
    bool ok = updateList(folderKey(dst), "folders", [&](std::vector<std::string>& folders) {
        folders.push_back(name);
        return true;
    });
    ok = ok && updateList(folderKey(src), "folders", [&](std::vector<std::string>& folders) {
        folders.erase(std::remove(folders.begin(), folders.end(), name), folders.end());
        return true;
    });
    return ok ? Status::OK : Status::BACKEND_ERROR;
}

void Drive::removeEverything() {
    removeTree("/");
    store_.del("usage:" + user_, "storage");
}

}  // namespace drive
