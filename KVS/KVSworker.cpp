//
// Created by David Ding on 3/28/25.
//

#include "KVSworker.h"
#include "constants.h"

#include <memory>
#include <fcntl.h>
#include <unistd.h>
#include <csignal>
#include <chrono>
#include <algorithm>

namespace KVS {
    volatile sig_atomic_t g_running = 1;
}

extern "C" void global_signal_handler(int sig);

void global_signal_handler(int sig) {
    if (sig == SIGINT || sig == SIGTERM) {
        KVS::g_running = 0;
    }
}

// Channel to another worker. A restarted peer has to be reachable again
// within a second: gRPC's default reconnect backoff grows to minutes, and
// without a local subchannel pool a new channel to the same address reuses
// the old connection that is still backing off.
static std::shared_ptr<grpc::Channel> peerChannel(const std::string& grpc_addr) {
    grpc::ChannelArguments args;
    args.SetInt(GRPC_ARG_INITIAL_RECONNECT_BACKOFF_MS, 100);
    args.SetInt(GRPC_ARG_MIN_RECONNECT_BACKOFF_MS, 100);
    args.SetInt(GRPC_ARG_MAX_RECONNECT_BACKOFF_MS, 1000);
    args.SetInt(GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL, 1);
    return grpc::CreateCustomChannel(grpc_addr, grpc::InsecureChannelCredentials(), args);
}

KVS::Worker::Worker() {
}

KVS::Worker::Worker(int port, const std::string& coord_ip, const std::string& coord_port,
                   const std::string& storage_dir, bool verbose_output)
    : port_num(port),
      coordinator_ip(coord_ip),
      coordinator_port(coord_port),
      storage_directory(storage_dir),
      verbose(verbose_output) {

    initialize();
}

KVS::Worker::~Worker() {}

int main(int argc, char *argv[]) {
    if (argc < 4) {
        std::cerr << "Usage: " << argv[0] << " -p <port> -c <coordinator_ip:port> [-v] <storage_dir>" << std::endl;
        exit(1);
    }
    int port_num = 8001;
    std::string coordinator_str;
    bool verbose = false;

    // parse command line arg
    int opt;
    while ((opt = getopt(argc, argv, "p:c:v")) != -1) {
        switch (opt) {
            case 'p':
                port_num = atoi(optarg);
                if (port_num < 0 || port_num > 65535) {
                    std::cerr << "Invalid port number" << std::endl;
                    exit(1);
                }
                break;
            case 'c':
                coordinator_str = optarg;
                break;
            case 'v':
                verbose = true;
                break;
            default:
                std::cerr << "Usage: " << argv[0] << " -p <port> -c <coordinator_ip:port> [-v] <storage_dir>" << std::endl;
                exit(1);
        }
    }

    if (optind >= argc) {
        std::cerr << "Missing storage directory argument" << std::endl;
        std::cerr << "Usage: " << argv[0] << " -p <port> -c <coordinator_ip:port> [-v] <storage_dir>" << std::endl;
        exit(1);
    }

    if (coordinator_str.empty()) {
        std::cerr << "Coordinator address not specified (-c option)" << std::endl;
        std::cerr << "Usage: " << argv[0] << " -p <port> -c <coordinator_ip:port> [-v] <storage_dir>" << std::endl;
        exit(1);
    }

    // parse coordinator address
    std::string coordinator_ip;
    std::string coordinator_port;
    size_t colon_pos = coordinator_str.find(':');
    if (colon_pos == std::string::npos) {
        std::cerr << "Invalid coordinator address format: " << coordinator_str << std::endl;
        std::cerr << "Expected format: <ip>:<port>" << std::endl;
        exit(1);
    }
    coordinator_ip = coordinator_str.substr(0, colon_pos);
    coordinator_port = coordinator_str.substr(colon_pos + 1);

    std::string storage_dir = argv[optind];

    auto worker = std::make_shared<KVS::Worker>(port_num, coordinator_ip, coordinator_port, storage_dir, verbose);

    std::thread grpc_thread([worker]() {
        std::cout << "Starting GRPC server..." << std::endl;
        worker->startGRPCServer();
    });
    grpc_thread.detach();

    worker->registerWorker();

    worker->startHeartBeatThread();

    signal(SIGINT, global_signal_handler);
    signal(SIGTERM, global_signal_handler);

    HttpServer server(port_num, coordinator_ip, std::stoi(coordinator_port));

    // register routes
    worker->workerInfoPage(server);

    worker->registerViewHandler(server, *worker);

    worker->putHandler(server, *worker);
    worker->getHandler(server, *worker);
    worker->cPutHandler(server, *worker);
    worker->deleteHandler(server, *worker);

    std::cout << "Starting KVS Worker on port " << port_num << std::endl;

    std::thread http_thread([&server]() {
        if (!server.start()) {
            std::cerr << "Failed to start worker HTTP server" << std::endl;
        }
    });
    http_thread.detach();

    while (KVS::g_running) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }

    std::cout << "Shutting down HTTP server..." << std::endl;
    server.stop();

    worker->doCheckPoint();
    worker->deregisterWorker();

    return 0;
}

void KVS::Worker::initialize() {
    primary_cache.clear();
    boost::filesystem::path dir_path(storage_directory);
    if (!boost::filesystem::exists(dir_path)) {
        if (boost::filesystem::create_directories(dir_path)) {
            if (verbose) {
                std::cout << "Directory not exist, created successfully!" << std::endl;
            }
        } else {
            std::cerr << "Directory not exist, creation filaed!" << std::endl;
            exit(1);
        }
    } else {
        if (verbose) {
            std::cout << "Target directory found." << std::endl;
        }
    }

    {
        std::string coord_addr = coordinator_ip + ":" + std::to_string(std::stoi(coordinator_port) + 100);
        std::cout << "Creating coordinator gRPC stub to: " << coord_addr << std::endl;
        auto channel = grpc::CreateChannel(coord_addr, grpc::InsecureChannelCredentials());
        coordinator_stub = CoordinatorService::NewStub(channel);
    }

    // add self to the hash ring
    hash_ring.setVnodeFactor(30);
    std::string selfAddr = worker_ip + ":" + std::to_string(port_num);
    hash_ring.addNode(selfAddr);
    std::cout << "[DEBUG] Added self node to hash ring: " << selfAddr << std::endl;

    replication_factor = 3;

    boost::filesystem::path worker_path = boost::filesystem::path(storage_directory) / "id";
    if (boost::filesystem::exists(worker_path)) {
        std::ifstream infile(worker_path.string());
        if (infile.is_open()) {
            std::getline(infile, worker_id);
            infile.close();
            if (verbose) {
                std::cout << "Id from the file: " << worker_id << std::endl;
            }
        } else {
            std::cerr << "Failed to open file: " << worker_path.string() << std::endl;
            worker_id = generateRandomId();
            std::ofstream outfile(worker_path.string(), std::ios::out | std::ios::trunc);
            outfile << worker_id;
            outfile.close();
        }
    } else {
        worker_id = generateRandomId();
        std::ofstream outfile(worker_path.string(), std::ios::out | std::ios::trunc);
        outfile << worker_id;
        outfile.close();
    }

    tablet = std::make_shared<Tablet>();
    last_cp_time = std::chrono::system_clock::now();

    loadFromCheckPoint();
    replayWal();
    {
        // A quick restart can find us still in the ring, taking writes before
        // the first sync round starts; they must survive that round.
        std::lock_guard<std::mutex> lock(cp_mutex);
        syncing = true;
        pending_ops.clear();
    }

    startCheckPointThread();

    // The coordinator does not list this node until registerWorker() runs, so
    // the first ring we see excludes us; syncing starts once we appear in it.
    {
        grpc::ClientContext ctx;
        ctx.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
        ClusterInfo info;
        if (coordinator_stub->GetClusterStatus(&ctx, Empty{}, &info).ok()) {
            applyClusterInfo(info);
        } else {
            std::cerr << "[WARN] Initial ClusterInfo fetch failed, waiting for WatchClusterStatus\n";
        }
    }

    std::thread(&Worker::watchClusterStatus, this).detach();
}

void KVS::Worker::startGRPCServer() {
    // grpc Port should be HTTP port + 100
    int grpc_port = port_num + 100;
    std::string server_address = "0.0.0.0:" + std::to_string(grpc_port);
    std::cout << "[GRPC] add listening port " << server_address << std::endl;

    try {
        grpc::ServerBuilder builder;
        
        // Set timeout options
        builder.AddChannelArgument(GRPC_ARG_KEEPALIVE_TIME_MS, 10000);
        builder.AddChannelArgument(GRPC_ARG_KEEPALIVE_TIMEOUT_MS, 5000);
        
        // Set port
        builder.AddListeningPort(server_address, grpc::InsecureServerCredentials());
        builder.RegisterService(this);

        std::cout << "[GRPC] Building server..." << std::endl;
        grpc_server_ = builder.BuildAndStart();
        if (!grpc_server_) {
            std::cerr << "[GRPC] Failed to start server" << std::endl;
            return;
        }
        std::cout << "[GRPC] Server built and started on " << server_address << std::endl;
    } catch (const std::exception& e) {
        std::cerr << "[GRPC] Error starting server: " << e.what() << std::endl;
        return;
    }

    try {
        grpc_server_->Wait();
    } catch (const std::exception& e) {
        std::cerr << "[GRPC] Server wait error: " << e.what() << std::endl;
    }
}

void KVS::Worker::registerWorker() {
    std::string coord_addr = coordinator_ip + ":" + std::to_string(std::stoi(coordinator_port) + 100);
    std::cout << "Registering worker to " << coord_addr << std::endl;
    RegisterReq req;
    req.set_worker_id(worker_id);
    req.set_ip(worker_ip);
    req.set_port(std::to_string(port_num));
    req.set_storage(storage_directory);
    RegisterResp resp;
    
    grpc::ClientContext context;
    // Set a shorter timeout to avoid waiting too long
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    
    // Output stub status
    std::cout << "Coordinator stub: " << (coordinator_stub ? "valid" : "NULL") << std::endl;
    
    grpc::Status status = coordinator_stub->Register(&context, req, &resp);
    if (status.ok()) {
        std::cout << "Worker registered successfully" << std::endl;
    } else {
        std::cerr << "Worker registration failed: " << status.error_code() << ": " 
                  << status.error_message() << std::endl;
    }
}

void KVS::Worker::startHeartBeatThread() {
    std::thread heart_beat_thread([this]() {
        while (KVS::g_running) {
            PingReq req;
            req.set_worker_id(worker_id);
            PingResp resp;
            grpc::ClientContext context;
            context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(2));
            grpc::Status status = coordinator_stub->Ping(&context, req, &resp);
            if (!status.ok() || !resp.alive()) {
                std::cerr << "Heartbeat failed, re-registering" << std::endl;
                registerWorker();
            }
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    });
    heart_beat_thread.detach();
}

void KVS::Worker::deregisterWorker() {
    DeregisterReq req;
    req.set_worker_id(worker_id);
    DeregisterResp resp;
    grpc::ClientContext context;
    grpc::Status status = coordinator_stub->Deregister(&context, req, &resp);
    if (status.ok()) {
        std::cout << "Worker deregistered successfully" << std::endl;
    } else {
        std::cerr << "Worker deregistration failed" << std::endl;
    }
}

std::unordered_set<std::string> KVS::Worker::needSyncPrimaries() {
    std::unordered_set<std::string> sources;
    const std::string selfAddr = worker_ip + ":" + std::to_string(port_num);

    int vnodeFactor = hash_ring.getVnodeFactor();

    // Iterate every vnode of every node in the ring (including ourselves)
    for (const auto &node : hash_ring.getAllNodes()) {
        for (int i = 0; i < vnodeFactor; ++i) {
            std::string vnodeKey = node + "#" + std::to_string(i);
            auto replicas = hash_ring.getReplicas(vnodeKey, replication_factor);
            if (replicas.empty()) continue;

            // Are we one of the replicas for this vnode?
            auto it = std::find(replicas.begin(), replicas.end(), selfAddr);
            if (it == replicas.end()) continue;

            size_t idx = std::distance(replicas.begin(), it);

            size_t src_idx;
            if (idx == 0) {
                // we are primary – pick next replica if exists
                src_idx = (replicas.size() > 1 ? 1 : 0);
            } else {
                // we are replica – pick primary (index 0)
                src_idx = 0;
            }

            if (replicas[src_idx] != selfAddr) {
                sources.insert(replicas[src_idx]);
            }
        }
    }

    return sources;
}

void KVS::Worker::applyClusterInfo(const ClusterInfo& info) {
    std::vector<std::string> members(info.members().begin(), info.members().end());
    int vnodes = info.vnode_factor() > 0 ? info.vnode_factor() : hash_ring.getVnodeFactor();
    hash_ring.reset(members, vnodes);
    int rf = std::min<int>(info.replication_factor(), members.size());
    replication_factor = std::max(1, rf);

    if ((long long)info.version() != hash_ring_version) {
        hash_ring_version = info.version();
        {
            // Promotions handed out by the coordinator belong to the old ring.
            std::lock_guard<std::mutex> lk(primary_cache_mutex);
            primary_cache.clear();
        }
        // A member may have restarted; connect to it afresh.
        std::lock_guard<std::mutex> lk(peer_channels_mutex);
        peer_channels.clear();
    }
}

void KVS::Worker::watchClusterStatus() {
    while (KVS::g_running) {
        Empty req;
        grpc::ClientContext ctx;
        auto reader = coordinator_stub->WatchClusterStatus(&ctx, req);

        ClusterInfo info;
        long long synced_version = -1;
        while (reader && reader->Read(&info)) {
            const auto& m = info.members();
            bool in_ring = std::find(m.begin(), m.end(), selfAddr()) != m.end();
            bool resync = in_ring && (long long)info.version() != synced_version;
            if (resync) {
                // Record writes before the new ring takes effect: from then on
                // we may take writes for rows whose peer copy is still coming.
                std::lock_guard<std::mutex> lock(cp_mutex);
                if (!syncing) pending_ops.clear();
                syncing = true;
            }
            applyClusterInfo(info);
            if (verbose) {
                std::cout << "[CLUSTER] v" << info.version() << " live=" << info.members_size()
                          << (in_ring ? "" : " (self not in ring)") << std::endl;
            }
            if (!resync) continue;

            // Membership changed: pull rows we are newly responsible for. Right
            // after a restart our disk copy may be stale, so ask every peer.
            std::lock_guard<std::mutex> round(sync_mutex);
            std::unordered_set<std::string> sources;
            if (initial_sync_done) {
                sources = needSyncPrimaries();
            } else {
                for (const auto& addr : m) {
                    if (addr != selfAddr()) sources.insert(addr);
                }
            }
            for (const auto& addr : sources) {
                std::cout << "[RECOVERY] Syncing from " << addr << std::endl;
                syncFromPrimary(addr);
            }
            {
                std::lock_guard<std::mutex> lock(cp_mutex);
                purgeOrphanRows();
                syncing = false;
                pending_ops.clear();
            }
            doCheckPoint();
            initial_sync_done = true;
            synced_version = info.version();
        }

        // Stream ended (coordinator restarted?): reconnect.
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
}

static constexpr const char* CHECKPOINT_HEADER = "KVSCHECKPOINT";

// Streams a snapshot of the live tablet. It is taken under cp_mutex, so it is
// consistent with every write acknowledged before it.
Status KVS::Worker::Recover(grpc::ServerContext* context, ServerReaderWriter<FileChunk, RecoveryRequest>* stream){
    RecoveryRequest req;
    if (!stream->Read(&req)) {
        return Status(grpc::StatusCode::INVALID_ARGUMENT, "no recovery request");
    }

    std::ostringstream snap(std::ios::binary);
    {
        std::lock_guard<std::mutex> lock(cp_mutex);
        snap.write(CHECKPOINT_HEADER, strlen(CHECKPOINT_HEADER));
        tablet->doCheckPoint(snap);
    }
    const std::string data = snap.str();

    constexpr size_t CHUNK_SIZE = 1 << 20;
    FileChunk chunk;
    chunk.set_is_snapshot(true);
    chunk.set_source_synced(initial_sync_done && merged_from_peer);
    for (size_t off = 0; off < data.size(); off += CHUNK_SIZE) {
        size_t n = std::min(CHUNK_SIZE, data.size() - off);
        chunk.set_data(data.data() + off, n);
        chunk.set_last_chunk(off + n >= data.size());
        if (!stream->Write(chunk)) {
            return Status(grpc::StatusCode::CANCELLED, "peer went away");
        }
    }
    return Status::OK;
}

void KVS::Worker::syncFromPrimary(const std::string& peer_addr) {
    // peer_addr is the peer's HTTP address (ip:httpPort); gRPC is on port + 100.
    std::string ip   = peer_addr.substr(0, peer_addr.find(':'));
    std::string port = peer_addr.substr(peer_addr.find(':') + 1);
    std::string grpc_addr = ip + ":" + std::to_string(getGRPCPort(port));
    auto stub = WorkerService::NewStub(peerChannel(grpc_addr));

    grpc::ClientContext ctx;
    ctx.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(60));
    auto stream = stub->Recover(&ctx);
    RecoveryRequest req;
    req.set_wal_offset(0);
    stream->Write(req);
    stream->WritesDone();

    std::string data;
    FileChunk chunk;
    bool peer_synced = false;
    while (stream->Read(&chunk)) {
        if (chunk.is_snapshot()) data += chunk.data();
        peer_synced = chunk.source_synced();
    }
    grpc::Status status = stream->Finish();

    Tablet peer;
    bool ok = status.ok();
    if (!ok) {
        std::cerr << "[RECOVERY] Recover RPC to " << peer_addr << " failed: " << status.error_message() << std::endl;
    } else {
        const size_t header_len = strlen(CHECKPOINT_HEADER);
        if (data.compare(0, header_len, CHECKPOINT_HEADER) != 0) {
            std::cerr << "[RECOVERY] Bad snapshot header from " << peer_addr << std::endl;
            ok = false;
        } else {
            std::istringstream in(data.substr(header_len), std::ios::binary);
            try {
                peer.loadFromCheckPoint(in);
            } catch (const std::exception& e) {
                std::cerr << "[RECOVERY] Bad snapshot from " << peer_addr << ": " << e.what() << std::endl;
                ok = false;
            }
        }
    }

    std::lock_guard<std::mutex> lock(cp_mutex);
    if (ok) {
        // Writes we took since the sync round began may be missing from the
        // snapshot. Our tablet already has them; apply them to the snapshot
        // too, so every row the merge installs is current. Replaying them on
        // the live tablet instead would walk each cell back through its
        // history while /get (no lock) reads it.
        for (auto& [is_put, row, col, val] : pending_ops) {
            if (is_put) peer.putCell(row, col, val);
            else peer.delCell(row, col);
        }
        mergeFromPeer(peer, peer_addr, !initial_sync_done, peer_synced);
        merged_from_peer = true;
    }
}

// Called with cp_mutex held.
//
// Rows we lack are always taken. After a restart our own copy may be stale,
// so a peer that has completed its own sync (it stayed up, or recovered
// first) and replicates the row overrides our copy, including deletions. A
// peer that is itself still recovering only fills gaps.
void KVS::Worker::mergeFromPeer(Tablet& peer, const std::string& peer_addr, bool startup, bool peer_synced) {
    const std::string self = selfAddr();
    auto authoritative = [&](const std::vector<std::string>& replicas) {
        return startup && peer_synced &&
               std::find(replicas.begin(), replicas.end(), peer_addr) != replicas.end();
    };

    int adopted = 0, dropped = 0;
    const auto peer_rows = peer.getRowMap();
    for (const auto& [row_key, row] : peer_rows) {
        auto replicas = hash_ring.getReplicas(row_key, replication_factor);
        if (std::find(replicas.begin(), replicas.end(), self) == replicas.end()) continue;
        if (tablet->hasRow(row_key) && !authoritative(replicas)) continue;
        tablet->replaceRow(row_key, row);
        ++adopted;
    }

    if (startup && peer_synced) {
        // Rows deleted while we were down are simply absent on the peer.
        for (const auto& [row_key, row] : tablet->getRowMap()) {
            if (peer_rows.count(row_key)) continue;
            auto replicas = hash_ring.getReplicas(row_key, replication_factor);
            if (authoritative(replicas)) {
                tablet->removeRow(row_key);
                ++dropped;
            }
        }
    }

    std::cout << "[RECOVERY] Merged from " << peer_addr << ": adopted " << adopted
              << " rows, dropped " << dropped << " stale rows" << std::endl;
}

void KVS::Worker::registerViewHandler(HttpServer& server, Worker& worker){
    server.registerHandler("/view", [this](const Request& req, Response& res, StoreClient&){
        int pageSize = req.hasParameter("size")
                    ? std::stoi(req.getParameter("size")) : 10;
        int pageNo   = req.hasParameter("page")
                    ? std::stoi(req.getParameter("page")) : 0;
        if(pageSize<=0) pageSize = 10;
        if(pageNo  <0)  pageNo   = 0;

        // Collect and sort all row keys
        std::vector<std::string> keys;
        {
            const auto& rm = tablet->getRowMap();
            keys.reserve(rm.size());
            for(auto& p : rm) keys.push_back(p.first);
        }
        std::sort(keys.begin(), keys.end());

        // Get the row key of the current page
        size_t begin = static_cast<size_t>(pageNo)*pageSize;
        size_t end   = std::min(begin+pageSize, keys.size());
        std::vector<std::string> pageKeys;
        for(size_t i=begin; i<end; ++i) pageKeys.push_back(keys[i]);

        // Statistical Column Set
        std::set<std::string> columns;
        for(auto& k : pageKeys){
            auto row = tablet->getCellRow(k);
            if(!row) continue;
            for(auto& cp : row->getCellMap())
                columns.insert(cp.first);
        }

        // Integrate HTML
        std::ostringstream html;
        html<<"<html><head><title>Table view</title></head><body>";
        html<<"<h3>Rows "<<begin<<" - "<<(end?end-1:0)<<"</h3>";
        html<<"<table border='1'><tr><th>Key</th>";
        for(auto& c: columns) html<<"<th>"<<escapeHtml(c)<<"</th>";
        html<<"</tr>";

        for(auto& k : pageKeys){
            auto row = tablet->getCellRow(k);
            html<<"<tr><td>"<<escapeHtml(k)<<"</td>";
            for(auto& c : columns){
                std::string val;
                if(row){
                    auto cell_map = row->getCellMap();
                    auto it = cell_map.find(c);
                    if(it != row->getCellMap().end()){
                        // Limit displayed value length to avoid huge allocations
                        const size_t MAX_DISPLAY_LEN = 256;  // bytes
                        const auto &vec = it->second.value;
                        size_t copyLen = std::min<size_t>(MAX_DISPLAY_LEN, vec.size());
                        val.assign(reinterpret_cast<const char*>(vec.data()), copyLen);
                        if(vec.size() > MAX_DISPLAY_LEN){
                            val += "…"; // indicate truncation
                        }
                    }
                }
                html<<"<td>"<<escapeHtml(val)<<"</td>";
            }
            html<<"</tr>";
        }
        html<<"</table>";

        // Pagination Links
        html<<"<p>";
        if(pageNo>0){
            html<<"<a href='/view?page="<<(pageNo-1)
                <<"&size="<<pageSize<<"'>Prev</a> ";
        }
        if(end < keys.size()){
            html<<"<a href='/view?page="<<(pageNo+1)
                <<"&size="<<pageSize<<"'>Next</a>";
        }
        html<<"</p></body></html>";

        // Set response
        res.setContentType("text/html");
        res.addHeader("Content-Length", std::to_string(html.str().size()));
        res.setBody(html.str());
    });
}

bool KVS::Worker::acceptsWritesFor(const std::string& row) {
    const auto replicas = hash_ring.getReplicas(row, replication_factor);
    if (!replicas.empty() && replicas[0] == selfAddr()) return true;
    std::lock_guard<std::mutex> lk(primary_cache_mutex);
    return primary_cache.count(row) > 0;
}

bool KVS::Worker::replicate(const std::string& row,
        const std::function<bool(WorkerService::Stub&, grpc::ClientContext&)>& rpc,
        std::string& detail) {
    const auto replicas = hash_ring.getReplicas(row, replication_factor);
    const std::string self = selfAddr();
    int targets = 1, acks = 1;   // this node already applied the write

    for (const auto& r : replicas) {
        if (r == self) continue;
        ++targets;

        std::shared_ptr<grpc::Channel> channel;
        {
            std::lock_guard<std::mutex> lk(peer_channels_mutex);
            auto& ch = peer_channels[r];
            if (!ch) {
                size_t colon = r.find(':');
                std::string addr = r.substr(0, colon) + ":" + std::to_string(getGRPCPort(r.substr(colon + 1)));
                ch = peerChannel(addr);
            }
            channel = ch;
        }
        auto stub = WorkerService::NewStub(channel);
        grpc::ClientContext ctx;
        ctx.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(3));
        if (rpc(*stub, ctx)) {
            ++acks;
        } else {
            std::cerr << "[REPL] " << r << " did not ack write to row " << row << std::endl;
        }
    }

    detail = std::to_string(acks) + "/" + std::to_string(targets) + " replicas acked";
    return acks >= targets / 2 + 1;
}

static void replyText(Response& res, const std::string& status, const std::string& body) {
    res.setStatus(status);
    res.setContentType("text/plain");
    res.setBody(body);
}

void KVS::Worker::putHandler(HttpServer& srv, Worker& self) {
    srv.registerHandler("/put", [this](const Request& req, Response& res, StoreClient&) {
        const std::string row = req.getParameter("row");
        const std::string col = req.getParameter("col");
        std::string val = req.getBody().empty() ? req.getParameter("val") : req.getBody();
        if (row.empty() || col.empty()) {
            replyText(res, http::BAD_REQUEST, "row/col parameters cannot be empty");
            return;
        }

        std::lock_guard<std::mutex> row_guard(rowLock(row));
        if (!acceptsWritesFor(row)) {
            replyText(res, http::BAD_REQUEST, "Request sent to non-primary node");
            return;
        }

        std::string r = row, c = col;
        put(r, c, val);

        std::string detail;
        bool ok = replicate(row, [&](WorkerService::Stub& stub, grpc::ClientContext& ctx) {
            SyncPutReq rq; rq.set_row(row); rq.set_col(col); rq.set_val(val);
            SyncPutResp rp;
            return stub.SyncPut(&ctx, rq, &rp).ok() && rp.ok();
        }, detail);
        if (!ok) {
            replyText(res, http::INTERNAL_ERROR, "Failed to reach quorum (" + detail + ")");
            return;
        }
        replyText(res, http::OK, "OK");
    });
}

void KVS::Worker::getHandler(HttpServer& server, KVS::Worker& worker) {
    // Reads are served by any replica and need no ordering lock.
    server.registerHandler("/get", [this, &worker](const Request& req, Response& res, StoreClient& client) {
        std::string row = req.getParameter("row");
        std::string col = req.getParameter("col");

        if (row.empty() || col.empty()) {
            replyText(res, http::BAD_REQUEST, "Bad Request: Missing row or column parameter");
            return;
        }

        std::string val;
        if (worker.get(row, col, val)) {
            res.setStatus(http::OK);
            res.setContentType("application/octet-stream");
            res.setBody(val);
        } else {
            replyText(res, http::NOT_FOUND, "Not Found");
        }
    });
}

void KVS::Worker::cPutHandler(HttpServer& server, KVS::Worker& worker)
{
    server.registerHandler("/cput", [this, &worker](const Request& req, Response& res, StoreClient&) {
        std::string row = req.getParameter("row");
        std::string col = req.getParameter("col");
        // StoreClient sends expected_len and puts the expected value in front
        // of the new one in the body; expected_val/expected query parameters
        // are accepted for small values.
        std::string expected_val, actual_val;
        if (req.hasParameter("expected_len")) {
            size_t n = 0;
            try {
                n = std::stoull(req.getParameter("expected_len"));
            } catch (...) {
                n = std::string::npos;
            }
            const std::string body = req.getBody();
            if (n > body.size()) {
                replyText(res, http::BAD_REQUEST, "Bad Request: expected_len exceeds body");
                return;
            }
            expected_val = body.substr(0, n);
            actual_val = body.substr(n);
        } else {
            const char* exp_name = req.hasParameter("expected_val") ? "expected_val" : "expected";
            if (!req.hasParameter(exp_name)) {
                replyText(res, http::BAD_REQUEST, "Bad Request: Missing parameter");
                return;
            }
            expected_val = req.getParameter(exp_name);
            actual_val = req.getBody();
        }
        if (row.empty() || col.empty()) {
            replyText(res, http::BAD_REQUEST, "Bad Request: Missing parameter");
            return;
        }

        std::lock_guard<std::mutex> row_guard(rowLock(row));
        if (!acceptsWritesFor(row)) {
            replyText(res, http::BAD_REQUEST, "Request sent to non-primary node");
            return;
        }

        if (!worker.cput(row, col, expected_val, actual_val)) {
            replyText(res, "409 Conflict", "Value did not match");
            return;
        }

        // Replicas receive the outcome as a plain put, so they cannot diverge
        // even if one of them missed an earlier write.
        std::string detail;
        bool ok = replicate(row, [&](WorkerService::Stub& stub, grpc::ClientContext& ctx) {
            SyncPutReq rq; rq.set_row(row); rq.set_col(col); rq.set_val(actual_val);
            SyncPutResp rp;
            return stub.SyncPut(&ctx, rq, &rp).ok() && rp.ok();
        }, detail);
        if (!ok) {
            replyText(res, http::INTERNAL_ERROR, "Failed to reach quorum (" + detail + ")");
            return;
        }
        replyText(res, http::OK, "OK");
    });
}

void KVS::Worker::deleteHandler(HttpServer& server, KVS::Worker& worker) {
    server.registerHandler("/delete", [this, &worker](const Request& req, Response& res, StoreClient& client) {
        std::string row = req.getParameter("row");
        std::string col = req.getParameter("col");

        if (row.empty() || col.empty()) {
            replyText(res, http::BAD_REQUEST, "Bad Request: Missing row or column");
            return;
        }

        std::lock_guard<std::mutex> row_guard(rowLock(row));
        if (!acceptsWritesFor(row)) {
            replyText(res, http::BAD_REQUEST, "Bad Request: Request not to primary");
            return;
        }

        // Deleting a missing cell is not an error: callers clean up optional
        // columns, and a retried delete must succeed.
        worker.del(row, col);

        std::string detail;
        bool ok = replicate(row, [&](WorkerService::Stub& stub, grpc::ClientContext& ctx) {
            SyncDelReq rq; rq.set_row(row); rq.set_col(col);
            SyncDelResp rp;
            return stub.SyncDel(&ctx, rq, &rp).ok() && rp.ok();
        }, detail);
        if (!ok) {
            replyText(res, http::INTERNAL_ERROR, "Failed to reach quorum (" + detail + ")");
            return;
        }
        replyText(res, http::OK, "OK");
    });
}

void KVS::Worker::workerInfoPage(HttpServer& server) {
    // Machine-readable state for tests and monitoring
    server.registerHandler("/status", [this](const Request& req, Response& res, StoreClient& client) {
        auto members = hash_ring.getAllNodes();
        bool in_ring = std::find(members.begin(), members.end(), selfAddr()) != members.end();
        std::ostringstream json;
        json << "{\"id\":\"" << worker_id << "\",\"addr\":\"" << selfAddr() << "\""
             << ",\"in_ring\":" << (in_ring ? "true" : "false")
             << ",\"synced\":" << (initial_sync_done ? "true" : "false")
             << ",\"authoritative\":" << (initial_sync_done && merged_from_peer ? "true" : "false")
             << ",\"ring_version\":" << hash_ring_version
             << ",\"members\":" << members.size()
             << ",\"rows\":" << tablet->getRowMap().size() << "}";
        res.setContentType("application/json");
        res.setBody(json.str());
    });

    server.registerHandler("/", [this](const Request& req, Response& res, StoreClient& client) {
        std::string html = R"(
            <html>
                <body>
                    <h1>KVS Worker</h1>
                    <p>Worker ID: )" + worker_id + R"(</p>
                    <p>Storage Directory: )" + storage_directory + R"(</p>
                </body>
            </html>
        )";
        res.setContentType("text/html");
        res.setBody(html);
    });
}

// Called with cp_mutex held.
void KVS::Worker::recordPending(bool is_put, const std::string& row, const std::string& col, const std::string& val) {
    if (syncing) pending_ops.emplace_back(is_put, row, col, val);
}

bool KVS::Worker::put(std::string& row, std::string& col, std::string& val) {
    std::lock_guard<std::mutex> lock(cp_mutex);
    logPut(row, col, val);
    tablet->putCell(row, col, val);
    recordPending(true, row, col, val);
    return true;
}

bool KVS::Worker::get(std::string& row, std::string& col, std::string& val) const {
    std::shared_ptr<Cell> cell = tablet->getCell(row, col);
    if (cell == NULL) {
        return false;
    }
    val = std::string(cell->value.begin(), cell->value.end());
    return true;
}

bool KVS::Worker::cput(std::string& row, std::string& col, std::string& expected_val, std::string& actual_val) {
    std::lock_guard<std::mutex> lock(cp_mutex);
    std::shared_ptr<Cell> cell = tablet->getCell(row, col);
    bool matches = cell ? cell->value == std::vector<uint8_t>(expected_val.begin(), expected_val.end())
                        : expected_val.empty();
    if (!matches) return false;
    // Log the outcome, not the condition, so WAL replay is deterministic.
    logPut(row, col, actual_val);
    tablet->putCell(row, col, actual_val);
    recordPending(true, row, col, actual_val);
    return true;
}

bool KVS::Worker::del(std::string& row, std::string& col) {
    std::lock_guard<std::mutex> lock(cp_mutex);
    logDel(row, col);
    recordPending(false, row, col, "");
    return tablet->delCell(row, col);
}


void KVS::Worker::doCheckPoint() {
    std::lock_guard<std::mutex> lock(cp_mutex);
    std::string cp_path = storage_directory + "/" + checkpoint_file;
    std::string temp_path = cp_path + ".tmp";

    std::ofstream snap(temp_path, std::ios::binary | std::ios::trunc);
    if (!snap) {
        std::cerr << "[CHECKPOINT] Failed to create checkpoint: " << temp_path << std::endl;
        return;
    }

    static constexpr const char* HEADER = "KVSCHECKPOINT";
    const uint32_t header_len = strlen(HEADER);
    snap.write(HEADER, header_len);

    std::cout << "[CHECKPOINT] Writing checkpoint header" << std::endl;

    try {
        tablet->doCheckPoint(snap);

        if (!snap.good()) {
            std::cerr << "[CHECKPOINT] Error writing checkpoint data" << std::endl;
            snap.close();
            boost::filesystem::remove(temp_path);
            return;
        }

        snap.flush();
        snap.close();

        boost::filesystem::path old_path(cp_path);
        boost::filesystem::path backup_path(cp_path + ".bak");
        boost::filesystem::path new_path(temp_path);

        if (boost::filesystem::exists(old_path)) {
            if (boost::filesystem::exists(backup_path)) {
                boost::filesystem::remove(backup_path);
            }
            boost::filesystem::rename(old_path, backup_path);
        }

        boost::filesystem::rename(new_path, old_path);
        std::cout << "[CHECKPOINT] Successfully created checkpoint: " << cp_path << std::endl;

        std::ofstream wal_clear(storage_directory + "/" + wal_file, std::ios::trunc);
        wal_entry_count = 0;
    } catch (const std::exception& e) {
        std::cerr << "[CHECKPOINT] Exception during checkpoint: " << e.what() << std::endl;
        if (snap.is_open()) snap.close();
        boost::filesystem::remove(temp_path);
    }
}

void KVS::Worker::startCheckPointThread() {
    std::thread cp_thread([this]() {
        while (KVS::g_running) {
            std::this_thread::sleep_for(std::chrono::seconds(cp_period));
            auto now = std::chrono::system_clock::now();
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_cp_time).count();
            if (elapsed >= cp_period * 1000 || wal_entry_count >= wal_entry_threshold) {
                doCheckPoint();
                last_cp_time = now;
            }
        }
    });
    cp_thread.detach();
}

void KVS::Worker::loadFromCheckPoint() {
    boost::filesystem::path checkpoint_path = boost::filesystem::path(storage_directory) / checkpoint_file;
    boost::filesystem::path backup_path = checkpoint_path.string() + ".bak";

    bool success = false;

    if (boost::filesystem::exists(checkpoint_path)) {
        success = loadFromCheckPointFile(checkpoint_path.string());
    }

    if (!success && boost::filesystem::exists(backup_path)) {
        std::cout << "[RECOVERY] Attempting to load from backup checkpoint" << std::endl;
        success = loadFromCheckPointFile(backup_path.string());
    }

    if (!success) {
        std::cout << "[RECOVERY] No valid checkpoint found, starting with empty state" << std::endl;
    }
}

bool KVS::Worker::loadFromCheckPointFile(const std::string& file_path) {
    std::ifstream snap(file_path, std::ios::binary);
    if (!snap.is_open()) {
        std::cerr << "[RECOVERY] Failed to open checkpoint file: " << file_path << std::endl;
        return false;
    }

    static constexpr const char* HEADER = "KVSCHECKPOINT";
    const uint32_t header_len = strlen(HEADER);
    std::vector<char> hdr(header_len + 1, '\0');
    snap.read(hdr.data(), header_len);

    std::cout << "[RECOVERY] Reading header: '" << hdr.data() << "'" << std::endl;

    if (strncmp(hdr.data(), HEADER, header_len) != 0) {
        std::cerr << "[RECOVERY] Checkpoint format error in file: " << file_path << std::endl;
        return false;
    }

    try {
        tablet->loadFromCheckPoint(snap);
        std::cout << "[RECOVERY] Successfully loaded checkpoint from: " << file_path << std::endl;
        return true;
    } catch (const std::exception& e) {
        std::cerr << "[RECOVERY] Error loading checkpoint data: " << e.what() << std::endl;
        return false;
    }
}

void KVS::Worker::replayWal() {
    const std::string wal_path = storage_directory + "/" + wal_file;
    std::ifstream wal(wal_path, std::ios::binary);
    if (!wal.is_open()) {
        std::cout << "[RECOVERY] No WAL file found or unable to open: " << wal_path << std::endl;
        return;
    }

    std::cout << "[RECOVERY] Starting WAL replay from: " << wal_path << std::endl;

    std::string line;
    int line_num = 0, ok = 0;

    while (std::getline(wal, line)) {
        ++line_num;
        if (line.empty()) continue;

        std::istringstream iss(line);
        std::string op, row, col;
        iss >> op >> row >> col;

        if (op == "PUTH" || op == "DELH") {
            // Hex-encoded row/col/value: keys may contain spaces.
            std::string r = fromHex(row), c = fromHex(col);
            if (op == "PUTH") {
                std::string hex;
                iss >> hex;
                std::string val = fromHex(hex);
                tablet->putCell(r, c, val);
                ok++;
            } else if (tablet->delCell(r, c)) {
                ok++;
            }
            continue;
        }

        // PUT
        if (op == "PUT") {
            std::string hex;       
            std::getline(iss, hex);
            hex = trim(hex);
            std::string val = fromHex(hex);

            tablet->putCell(row, col, val);
            ok++;
        }

        // DEL
        else if (op == "DEL") {
            if (tablet->delCell(row, col)) ok++;
        }

        // CPUT
        else if (op == "CPUT") {
            std::string rest; std::getline(iss, rest);
            rest = trim(rest);
            size_t comma = rest.find(',');
            if (comma == std::string::npos) {
                std::cerr << "[RECOVERY] Bad CPUT @ line " << line_num << std::endl;
                continue;
            }
            std::string hexExp = trim(rest.substr(0, comma));
            std::string hexAct = trim(rest.substr(comma + 1));

            if (tablet->cPut(row, col, fromHex(hexExp), fromHex(hexAct)))
                ok++;
        }

        else {
            std::cerr << "[RECOVERY] Unknown op '" << op << "' @ line " << line_num << std::endl;
        }
    }

    std::cout << "[RECOVERY] WAL replay complete: " << ok << "/" << line_num
              << " operations applied successfully." << std::endl;

    // After applying WAL, remove rows that this node should no longer hold
    purgeOrphanRows();
}

void KVS::Worker::purgeOrphanRows() {
    const std::string selfAddr = worker_ip + ":" + std::to_string(port_num);

    std::vector<std::string> to_delete;
    {
        const auto &rm = tablet->getRowMap();
        for (const auto &p : rm) {
            const std::string &row_key = p.first;
            auto replicas = hash_ring.getReplicas(row_key, replication_factor);
            if (std::find(replicas.begin(), replicas.end(), selfAddr) == replicas.end()) {
                // No longer responsible for this key
                to_delete.push_back(row_key);
            }
        }
    }

    for (const auto &rk : to_delete) {
        tablet->removeRow(rk);
        std::cout << "[RECOVERY] Purged orphan row: " << rk << std::endl;
    }
}

void KVS::Worker::logPut(const std::string& row,const std::string& col,const std::string& val){
    std::ofstream wal(storage_directory + "/" + wal_file, std::ios::app | std::ios::binary);
    wal << "PUTH " << toHex(row) << " " << toHex(col) << " " << toHex(val) << "\n";
    wal.flush();
    fsyncFile(storage_directory + "/" + wal_file);
    wal_entry_count++;
}
void KVS::Worker::logDel(const std::string& row,const std::string& col){
    std::ofstream wal(storage_directory + "/" + wal_file, std::ios::app | std::ios::binary);
    wal << "DELH " << toHex(row) << " " << toHex(col) << "\n";
    wal.flush();
    fsyncFile(storage_directory + "/" + wal_file);
    wal_entry_count++;
}

// Replica-side handlers apply the primary's decision. They take no row lock
// (see rowLock), only cp_mutex inside put/del.
Status KVS::Worker::SyncPut(grpc::ServerContext* context, const SyncPutReq* request, SyncPutResp* response) {
    std::string row = request->row();
    std::string col = request->col();
    std::string val = request->val();
    put(row, col, val);
    response->set_ok(true);
    return grpc::Status::OK;
}

Status KVS::Worker::SyncCPut(grpc::ServerContext* context, const SyncCPutReq* request, SyncCPutResp* response) {
    std::string row = request->row();
    std::string col = request->col();
    std::string expected = request->expected_val();
    std::string actual = request->actual_val();

    bool success = cput(row, col, expected, actual);
    response->set_ok(success);
    return grpc::Status::OK;
}

Status KVS::Worker::SyncDel(grpc::ServerContext* context, const SyncDelReq* request, SyncDelResp* response) {
    std::string row = request->row();
    std::string col = request->col();
    del(row, col);
    response->set_ok(true);
    return grpc::Status::OK;
}

Status KVS::Worker::PromotePrimary(grpc::ServerContext* context, const PromotePrimaryReq* request, PromotePrimaryResp* response) {
    std::lock_guard<std::mutex> lock(primary_cache_mutex);
    if (primary_cache.insert(request->key()).second && verbose) {
        std::cout << "[PROMOTE] Promoted as primary for key: " << request->key() << std::endl;
    }
    response->set_ok(true);
    return Status::OK;
}