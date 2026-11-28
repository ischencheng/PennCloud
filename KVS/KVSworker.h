//
// Created by David Ding on 3/28/25.
//

#ifndef KVSWORKER_H
#define KVSWORKER_H
#include <iostream>
#include <string>
#include <thread>
#include <chrono>
#include <sstream>
#include <curl/curl.h>
#include <boost/filesystem.hpp>
#include <fstream>
#include <getopt.h>
#include <random>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <grpcpp/grpcpp.h>
#include <algorithm>
#include <csignal>
#include <array>
#include <functional>
#include <tuple>

#include "gen/kvs.grpc.pb.h"
#include "../frontend/server/http_server.h"
#include "../frontend/server/constants.h"
#include "../frontend/server/store_client.h"
#include "../frontend/server/response.h"
#include "../frontend/server/request.h"
#include "../frontend/server/utils.h"
#include "KVStablet.h"
#include "util.h"
#include "KVShashring.h"

using grpc::Channel;
using grpc::ClientContext;
using grpc::Status;
using grpc::Server;
using grpc::ServerBuilder;
using grpc::ServerContext;
using grpc::ClientReader;
using grpc::ServerReaderWriter;

using kvs::CoordinatorService;
using kvs::RegisterReq;
using kvs::RegisterResp;
using kvs::DeregisterReq;
using kvs::DeregisterResp;
using kvs::PingReq;
using kvs::PingResp;
using kvs::Empty;
using kvs::ClusterInfo;
using kvs::PromotePrimaryReq;
using kvs::PromotePrimaryResp;

using kvs::WorkerService;
using kvs::SyncPutReq;
using kvs::SyncPutResp;
using kvs::SyncCPutReq;
using kvs::SyncCPutResp;
using kvs::SyncDelReq;
using kvs::SyncDelResp;
using kvs::RecoveryRequest;
using kvs::FileChunk;

namespace KVS {

    extern volatile sig_atomic_t g_running;

    class Worker : public WorkerService::Service {
		private:
			int port_num;
			std::string coordinator_ip;
			std::string coordinator_port;
			std::string storage_directory;
			std::string worker_id;
			std::string worker_ip = "127.0.0.1";
			bool verbose;

			std::unique_ptr<CoordinatorService::Stub> coordinator_stub;

			std::unique_ptr<grpc::Server> grpc_server_;

			HashRing hash_ring;
			long long hash_ring_version = -1;
			int replication_factor;

			std::string checkpoint_file = "checkpoint.snapshot";
			std::string wal_file = "wal.log";

			const int cp_period = 5; 

			const int wal_entry_threshold = 5000;

			std::atomic<int> wal_entry_count = 0;
			std::chrono::time_point<std::chrono::system_clock> last_cp_time;

			// Writes coordinated by this node as primary are serialized per row
			// (striped), so replicas see each row's updates in primary order.
			// Replica-side Sync* handlers must not take these locks, otherwise
			// two primaries replicating to each other deadlock.
			std::array<std::mutex, 64> row_locks;
			std::mutex& rowLock(const std::string& row) {
				return row_locks[std::hash<std::string>{}(row) % row_locks.size()];
			}

			std::shared_ptr<Tablet> tablet;
			std::mutex cp_mutex;   // guards tablet mutations, WAL, checkpoint, sync state

			// During a sync round (and from startup until the first one ends)
			// every local mutation is also recorded here and applied to each
			// peer snapshot before it is merged.
			bool syncing = false;
			std::vector<std::tuple<bool, std::string, std::string, std::string>> pending_ops;
			std::atomic<bool> initial_sync_done{false};
			// Set once we merged a peer's copy. Until then (e.g. first node up
			// after a full restart) our data is only our disk state, so we do
			// not present it as authoritative to recovering peers.
			std::atomic<bool> merged_from_peer{false};
			std::mutex sync_mutex;   // one sync round at a time

			// Rows the coordinator promoted us to coordinate although we are not
			// replica 0 in our ring view. Cleared whenever the ring changes.
			std::unordered_set<std::string> primary_cache;
			std::mutex primary_cache_mutex;

			std::unordered_map<std::string, std::shared_ptr<grpc::Channel>> peer_channels;
			std::mutex peer_channels_mutex;

			void appendToWal(const std::string& op);

			void startCheckPointThread();

			void loadFromCheckPoint();

			bool loadFromCheckPointFile(const std::string& file_path);

			void replayWal();

			// Remove rows for which this node is no longer in the replica set
			void purgeOrphanRows();

			void logPut(const std::string& row,const std::string& col,const std::string& val);
			void logDel(const std::string& row,const std::string& col);
			void recordPending(bool is_put, const std::string& row, const std::string& col, const std::string& val);

			std::string selfAddr() const { return worker_ip + ":" + std::to_string(port_num); }
			void applyClusterInfo(const ClusterInfo& info);
			// True when this node may coordinate writes for row (promotes itself
			// when the hash ring makes it replica 0).
			bool acceptsWritesFor(const std::string& row);
			// Runs rpc against every other replica of row. Returns true when a
			// majority of the replica set (including this node) acknowledged.
			bool replicate(const std::string& row,
				const std::function<bool(WorkerService::Stub&, grpc::ClientContext&)>& rpc,
				std::string& detail);
			void mergeFromPeer(Tablet& peer, const std::string& peer_addr, bool startup, bool peer_synced);

		public:
			Worker(int port, const std::string& coord_ip, const std::string& coord_port,
			const std::string& storage_dir, bool verbose_output = false);

			Worker();

			~Worker();

			// initializer
			void initialize();

			void registerWorker();
			void deregisterWorker();
			void doCheckPoint();

			std::unordered_set<std::string> needSyncPrimaries();

			std::string getWorkerId() const { return worker_id; }
			std::string getStorageDirectory() const { return storage_directory; }
			int getPort() const { return port_num; }

			void startGRPCServer();
			void watchClusterStatus();

			Status Recover(grpc::ServerContext* context, ServerReaderWriter<FileChunk, RecoveryRequest>* stream);

			void syncFromPrimary(const std::string& primary_addr);

			// ping request
			void startPingThread();
			void startHeartBeatThread();

			std::shared_ptr<Tablet> getTablet() { return tablet; }

			// registering routes
			void workerInfoPage(HttpServer& server);

			void registerViewHandler(HttpServer& server, Worker& worker);

			void putHandler(HttpServer& server, Worker& worker);
			void getHandler(HttpServer& server, Worker& worker);
			void cPutHandler(HttpServer& server, Worker& worker);
			void deleteHandler(HttpServer& server, Worker& worker);

			bool put(std::string& row, std::string& col, std::string& val);
			bool get(std::string& row, std::string& col, std::string& val) const;
			// Writes new_val when the cell equals expected_val; an empty
			// expected_val also matches a missing cell (create if absent).
			bool cput(std::string& row, std::string& col, std::string& expected_val, std::string& new_val);
			bool del(std::string& row, std::string& col);

			Status SyncPut(grpc::ServerContext* context, const SyncPutReq* request, SyncPutResp* response);
			Status SyncCPut(grpc::ServerContext* context, const SyncCPutReq* request, SyncCPutResp* response);
			Status SyncDel(grpc::ServerContext* context, const SyncDelReq* request, SyncDelResp* response);

			Status PromotePrimary(grpc::ServerContext* context, const PromotePrimaryReq* request, PromotePrimaryResp* response);
    };
}

#endif //KVSWORKER_H