#ifndef KVSHASHRING_H
#define KVSHASHRING_H

#include <string>
#include <vector>
#include <map>
#include <mutex>
#include <functional>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <openssl/sha.h>
#include <set>

namespace KVS {
    class HashRing {
        private:
            std::map<uint64_t, std::string> ring_;
            int virtual_nodes_;
            mutable std::mutex ring_mutex_;

            uint64_t hash(const std::string& s) {
                unsigned char buf[SHA_DIGEST_LENGTH];
                SHA1(reinterpret_cast<const unsigned char*>(s.data()), s.size(), buf);
                uint64_t h = 0;
                for (int i = 0; i < 8; ++i) {
                    h = (h << 8) | buf[i];
                }
                return h;
            }

        public:
            HashRing(int virtual_nodes = 40) : virtual_nodes_(virtual_nodes) {}

            void addNode(const std::string& node) {
                std::lock_guard<std::mutex> lock(ring_mutex_);
                for (int i = 0; i < virtual_nodes_; ++i) {
                    auto vnode_key = node + "#" + std::to_string(i);
                    uint64_t vnode_hash = hash(vnode_key);
                    ring_[vnode_hash] = node;
                }
            }

            void removeNode(const std::string& node) {
                std::lock_guard<std::mutex> lock(ring_mutex_);
                for (int i = 0; i < virtual_nodes_; ++i) {
                    auto vnode_key = node + "#" + std::to_string(i);
                    uint64_t vnode_hash = hash(vnode_key);
                    ring_.erase(vnode_hash);
                }
            }

        std::vector<std::string> getReplicas(const std::string& key, int num_replicas=3) {
                std::lock_guard<std::mutex> lock(ring_mutex_);
                std::vector<std::string> ret;
                if (ring_.empty() || num_replicas <= 0) {
                    return ret;
                }

                uint64_t key_hash = hash(key);
                auto it = ring_.lower_bound(key_hash);
                if (it == ring_.end()) {
                    it = ring_.begin();
                }

                std::set<std::string> added;

                int safety = ring_.size();

                while ((int)ret.size() < num_replicas && safety > 0) {
                    if (added.find(it->second) == added.end()) {
                        ret.push_back(it->second);
                        added.insert(it->second);
                    }
                    ++it;
                    if (it == ring_.end()) {
                        it = ring_.begin();
                    }
                    --safety;
                }

                return ret;
            }

            // Rebuild the ring in one step so readers never see it half-built
            void reset(const std::vector<std::string>& nodes, int vnode_factor) {
                std::lock_guard<std::mutex> lock(ring_mutex_);
                virtual_nodes_ = vnode_factor;
                ring_.clear();
                for (const auto& node : nodes) {
                    for (int i = 0; i < virtual_nodes_; ++i) {
                        ring_[hash(node + "#" + std::to_string(i))] = node;
                    }
                }
            }

            int getVnodeFactor() {
                std::lock_guard<std::mutex> lock(ring_mutex_);
                return virtual_nodes_;
            }

            void clear() {
                std::lock_guard<std::mutex> lock(ring_mutex_);
                ring_.clear();
            }

            void setVnodeFactor(int vnode_factor) {
                std::lock_guard<std::mutex> lock(ring_mutex_);
                virtual_nodes_ = vnode_factor;
            }

            // Return a vector of all unique node addresses currently in the ring.
            std::vector<std::string> getAllNodes() {
                std::lock_guard<std::mutex> lock(ring_mutex_);
                std::set<std::string> uniq;
                for (const auto &pair : ring_) {
                    uniq.insert(pair.second);
                }
                return std::vector<std::string>(uniq.begin(), uniq.end());
            }
    };
}

#endif