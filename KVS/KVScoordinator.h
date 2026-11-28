//
// Created by David Ding on 3/28/25.
//

#ifndef KVSCOORDINATOR_H
#define KVSCOORDINATOR_H

#include <getopt.h>
#include <iostream>
#include <ostream>
#include <vector>
#include <unordered_map>
#include <chrono>
#include <string>
#include <grpcpp/grpcpp.h>

#include "KVSworkerInfo.h"
#include "KVShashring.h"
#include "../frontend/server/http_server.h"
#include "../frontend/server/constants.h"
#include "../frontend/server/store_client.h"
#include "../frontend/server/response.h"
#include "../frontend/server/request.h"
#include "../frontend/server/utils.h"
#include "../frontend/server/load_balancer.h"
#include "gen/kvs.grpc.pb.h"
#include "util.h"

using grpc::Channel;
using grpc::ClientContext;
using grpc::Status;
using grpc::Server;
using grpc::ServerBuilder;
using grpc::ServerContext;
using grpc::ServerWriter;

using kvs::CoordinatorService;
using kvs::RegisterReq;
using kvs::RegisterResp;
using kvs::DeregisterReq;
using kvs::DeregisterResp;
using kvs::PingReq;
using kvs::PingResp;
using kvs::Empty;
using kvs::ClusterInfo;
using kvs::RegisterLoadBalancerReq;
using kvs::RegisterLoadBalancerResp;
using kvs::DeregisterLoadBalancerReq;
using kvs::DeregisterLoadBalancerResp;
using kvs::LoadBalancerInfo;
using kvs::ServerInfoProto;
using kvs::ServerPingReq;
using kvs::ServerPingResp;


#define NUM_PARTITIONS 2
#define REPLICATION_FACTOR 3
#define WORKER_TIMEOUT_MS 6000
namespace KVS {

	struct LoadBalancerInfo {
		std::string load_balancer_id;
		std::string ip;
		std::string port;
		std::vector<ServerInfoProto> servers;

		LoadBalancerInfo() {}
		LoadBalancerInfo(const std::string& id, const std::string& ip, const std::string& port)
			: load_balancer_id(id), ip(ip), port(port) {}
	};

	class Coordinator : public CoordinatorService::Service {
		private:
			HttpServer* server_;

			HashRing hash_ring = HashRing(30);
			long long hash_ring_version = 0;
			std::mutex version_lock;
			
			std::unordered_map<std::string, WorkerInfo> worker_map;
			std::mutex worker_map_lock;

			std::unordered_map<std::string, std::string> primary_cache; // key(row:col) -> primary_id
			std::mutex primary_cache_mutex;

			std::map<std::string, std::shared_ptr<CoordinatorService::Stub>> stub_map;
			std::map<std::string, std::shared_ptr<Channel> > channel_map;

			std::shared_ptr<LoadBalancerInfo> load_balancer_info;

			std::thread lb_monitor_thread_;
			std::mutex lb_info_mutex_;

			int port_num = 8000;
			int http_port_num;
			std::string coordinator_ip = "localhost";
			bool verbose = false;

			// black list mechanism related
			std::unordered_set<std::string> killed_workers;
			std::mutex killed_workers_lock;
			std::chrono::seconds killed_block_time{60};
			std::unordered_map<std::string, std::chrono::time_point<std::chrono::steady_clock>> kill_timestamps;

			void shutdown();

		public:
			Coordinator(HttpServer* server) : server_(server) {
				port_num = server->getPort();
				coordinator_ip = "localhost";
			}
			~Coordinator();

			void initialize();

			void registerRoutes();

			Status Register(grpc::ServerContext *context, const RegisterReq *request, RegisterResp *response) override;

			Status Deregister(grpc::ServerContext *context, const DeregisterReq *request, DeregisterResp *response) override;

			Status Ping(grpc::ServerContext *context, const PingReq *request, PingResp *response) override;

			Status WatchClusterStatus(grpc::ServerContext *context, const Empty *request, ServerWriter<ClusterInfo>* writer) override;

			Status GetClusterStatus(grpc::ServerContext *context, const Empty *request, ClusterInfo *response) override;

			Status RegisterLoadBalancer(grpc::ServerContext *context, const RegisterLoadBalancerReq *request, RegisterLoadBalancerResp *response) override;

			Status DeregisterLoadBalancer(grpc::ServerContext *context, const DeregisterLoadBalancerReq *request, DeregisterLoadBalancerResp *response) override;

			void restartWorker(const std::string& id);
			void killWorker(const std::string& id);
			void killFrontend(const std::string& port);
			void restartFrontend(const std::string& port);

			std::vector<WorkerInfo> getWorkers();

			void startGRPCServer();

			void checkInWorkerStatus();

			// Increments the ring version; call with worker_map_lock held or not.
			void bumpRingVersion();
			void fillClusterInfo(ClusterInfo& info);

			void startCheckInThread();

			void handleFailedWorkers(const std::vector<std::string>& failed_worker_ids);

			std::unordered_map<std::string, WorkerInfo>& getWorkerMap() {
				return worker_map;
			}

			WorkerInfo getWorker(const std::string& id);

			void startLoadBalancerMonitorThread();

			void promotePrimaryIfNeeded(const std::string& key);

			bool sendPromoteRequest(const std::string& primary_id, const std::string& key);
	};
}

#endif //KVSCOORDINATOR_H