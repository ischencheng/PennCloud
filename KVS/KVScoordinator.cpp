//
// Created by David Ding on 3/28/25.
//

#include "KVScoordinator.h"
#include "KVSworkerInfo.h"
#include <unistd.h>
#include <signal.h>

int port_num = 8000;
bool verbose = false;
volatile sig_atomic_t running = 1;
std::string coordinator_ip = "127.0.0.1";
void signal_handler(int signal) {
    if (signal == SIGINT || signal == SIGTERM) {
        std::cout << "[SIGNAL] Received " << signal << ", shutting down coordinator..." << std::endl;
        running = 0;
    }
}

int main(int argc, char *argv[]) {
    int opt;
    while ((opt = getopt(argc, argv, "p:h:v")) != -1) {
        switch (opt) {
            case 'p': {
                int input_port = atoi(optarg);
                if (input_port < 0 || input_port > 65535) {
                    std::cerr << "Invalid port number" << std::endl;
                    exit(1);
                }
                port_num = input_port;
                break;
            }
            case 'h':
                coordinator_ip = optarg;
                break;
            case 'v':
                verbose = true;
                break;
            default:
                std::cerr << "Usage: " << argv[0] << " -p <port> [-h <ip>] [-v]" << std::endl;
        }
    }

    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    HttpServer server = HttpServer(port_num, coordinator_ip + ":" + std::to_string(port_num), port_num);

    auto coordinator = new KVS::Coordinator(&server);

    coordinator->registerRoutes();

    coordinator->startLoadBalancerMonitorThread();

    std::thread grpc_thread([&]() {
        coordinator->startGRPCServer();
    });
    grpc_thread.detach();

    coordinator->startCheckInThread();
    
    std::cout << "Starting coordinator on port " << port_num << std::endl;
    if (!server.start()) {
        std::cerr << "Failed to start server" << std::endl;
        delete coordinator;
        return 1;
    }

    while (running) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }

    server.stop();

    delete coordinator;

    return 0;
}

void KVS::Coordinator::registerRoutes() {
  
    // getting the server responsible for a row (user) at the initial request
    server_->registerHandler("/getworker", [this](const Request& req, Response& res, StoreClient& client) {
        std::string row = req.getParameter("row");
        std::string col = req.getParameter("col");

        if (row.empty() || col.empty()) {
            res.setStatus(http::BAD_REQUEST);
            res.setContentType("text/plain");
            res.setBody("Bad Request: Missing row parameter");
            return;
        }

        std::string key = row;
        std::vector<std::string> replicas;
        try {
            replicas = this->hash_ring.getReplicas(key, 3);
        } catch (const std::exception& e) {
            std::cerr << "Error getting replicas for key " << key << ": " << e.what() << std::endl;
            res.setStatus(http::INTERNAL_ERROR);
            res.setContentType("text/plain");
            res.setBody("Internal Server Error: Could not get replicas");
            return;
        }
        
        // check if there are active replicas
        if (replicas.empty()) {
            std::cerr << "[FAIL] No replicas found for key: " << key << std::endl;
            res.setStatus(http::NOT_FOUND);
            res.setContentType("text/plain");
            res.setBody("Not Found: No replicas found for key");
            return;
        }

        // try to promote the appropriate replica as primary
        this->promotePrimaryIfNeeded(key);
        
        // find the first active node as primary
        std::string primary_address = "";
        {
            std::lock_guard<std::mutex> map_lock(worker_map_lock);
            for (const auto& replica : replicas) {
                for (const auto& [id, worker] : worker_map) {
                    if (worker.getIp() + ":" + worker.getPort() == replica && worker.isActive()) {
                        primary_address = replica;
                        break;
                    }
                }
                if (!primary_address.empty()) break;
            }
        }

        if (primary_address.empty()) {
            std::cerr << "[FAIL] No active replica found for key: " << key << std::endl;
            res.setStatus(http::NOT_FOUND);
            res.setContentType("text/plain");
            res.setBody("Not Found: No active replica found for key");
            return;
        }

        // return the selected primary address
        res.setStatus(http::OK);
        res.setContentType("text/plain");
        res.setBody(primary_address);
    });

    // All active replicas for a row, primary first, one per line. Clients
    // read from the next replica when the primary is unreachable.
    server_->registerHandler("/getreplicas", [this](const Request& req, Response& res, StoreClient& client) {
        std::string row = req.getParameter("row");
        if (row.empty()) {
            res.setStatus(http::BAD_REQUEST);
            res.setContentType("text/plain");
            res.setBody("Bad Request: Missing row parameter");
            return;
        }

        std::vector<std::string> replicas = hash_ring.getReplicas(row, REPLICATION_FACTOR);
        promotePrimaryIfNeeded(row);

        std::unordered_map<std::string, bool> active;
        {
            std::lock_guard<std::mutex> map_lock(worker_map_lock);
            for (const auto& [id, worker] : worker_map) {
                active[worker.getIp() + ":" + worker.getPort()] = worker.isActive();
            }
        }
        std::string body;
        for (const auto& r : replicas) {
            if (active[r]) body += r + "\n";
        }
        if (body.empty()) {
            res.setStatus(http::NOT_FOUND);
            res.setContentType("text/plain");
            res.setBody("Not Found: No active replica found for key");
            return;
        }
        res.setStatus(http::OK);
        res.setContentType("text/plain");
        res.setBody(body);
    });

    server_->registerHandler("/workers", [this](const Request& req, Response& res, StoreClient& client) {
        std::stringstream html;

        html << "<html><head><title>Worker List</title></head><body>";
        html << "<h2>Registered Workers</h2>";
        html << "<table border='1' cellpadding='6' cellspacing='0'>";
        html << "<tr><th>ID</th><th>IP</th><th>HTTP Port</th><th>Stub Port</th><th>Status</th></tr>";

        auto& worker_map = this->getWorkerMap();
        long long currentTime = currentTimeMillis();

        for (const auto& [id, worker] : worker_map) {
            bool isActive = worker.isActive();

            html << "<tr>";
            html << "<td>" << worker.getId() << "</td>";
            html << "<td>" << worker.getIp() << "</td>";
            html << "<td>" << worker.getPort() << "</td>";
            html << "<td>" << worker.getStubPort() << "</td>";
            html << "<td style='color:" << (isActive ? "green" : "red") << "'>"
                 << (isActive ? "Active" : "Inactive") << "</td>";
            html << "</tr>";
        }

        html << "</table></body></html>";

        res.setContentType("text/html");
        res.setBody(html.str());
    });

    // coordinator main page
    server_->registerHandler("/", [](const Request& req, Response& res, StoreClient& client) {
        std::string html = R"(
            <html>
                <body>
                    <h1>KVS Coordinator</h1>
                </body>
            </html>
        )";
        res.setContentType("text/html");
        res.setBody(html);
    });

    server_->registerHandler("/partitions", [this](const Request& req, Response& res, StoreClient& client) {
        // Get the current node list (physical nodes)
        std::set<std::string> nodes;
        for (auto& [id, info] : worker_map) {
            if (info.isActive()) {
                nodes.insert(info.getIp() + ":" + info.getPort());
            }
        }
        int N = nodes.size();
        if (N == 0) {
            res.setStatus(http::OK);
            res.setContentType("text/html");
            res.setBody("<html><body><p>No nodes available</p></body></html>");
            return;
        }

        // Calculate SVG dimensions and circle parameters
        const int width = 600, height = 600;
        const int cx = width/2, cy = height/2, r = 200;

        // Generate SVG header
        std::ostringstream svg;
        svg << "<svg width='"<<width<<"' height='"<<height<<"' "
            "viewBox='0 0 " << width << " " << height << "' "
            "xmlns='http://www.w3.org/2000/svg'>\n";
        // Draw the circle
        svg << "<circle cx='"<<cx<<"' cy='"<<cy<<"' r='"<<r
            <<"' fill='none' stroke='#888' stroke-width='2'/>\n";

        // Traverse the nodes and place them on the circle
        int idx = 0;
        for (auto& addr : nodes) {
            double theta = 2.0 * M_PI * idx / N;
            double x = cx + r * cos(theta);
            double y = cy + r * sin(theta);
            // Node circle
            svg << "<circle cx='"<<x<<"' cy='"<<y
                <<"' r='10' fill='#4CAF50'/>\n";
            // Text label to avoid overlap with the circle
            // Adjust the text position to be outside the circle
            double tx = cx + (r+20) * cos(theta);
            double ty = cy + (r+20) * sin(theta);
            svg << "<text x='"<<tx<<"' y='"<<ty
                <<"' font-size='12' text-anchor='middle' alignment-baseline='middle'>"
                << addr << "</text>\n";
            ++idx;
        }
        svg << "</svg>\n";

        // Embed the SVG in HTML
        std::ostringstream html;
        html << "<!DOCTYPE html><html><head><meta charset='utf-8'>"
            << "<title>Hash Ring Visualization</title>"
            << "<style>body{font-family:Arial;} svg{background:#f9f9f9;}</style>"
            << "</head><body>"
            << "<h2>Consistent Hashing Ring</h2>"
            << svg.str()
            << "</body></html>";

        res.setStatus(http::OK);
        res.setContentType("text/html");
        res.setBody(html.str());
    });

    server_->registerHandler("/admin", [this](const Request& req, Response& res, StoreClient& client) {
        std::stringstream html;

        html << "<html><head><title>Admin Console</title>"
             << "<meta http-equiv='refresh' content='5'>" 
             << "<style>table{border-collapse:collapse;margin-bottom:20px;}td,th{padding:8px;border:1px solid #ddd;}</style>"
             << "</head><body>";

        // First title and table: Registered Workers
        html << "<h2>Registered Workers</h2>";
        html << "<table border='1' cellpadding='6' cellspacing='0'>";
        html << "<tr><th>ID</th><th>IP</th><th>HTTP Port</th><th>Stub Port</th><th>Status</th><th colspan='2'>Control Panel</th></tr>";

        auto& worker_map = this->getWorkerMap();
        long long currentTime = currentTimeMillis();

        for (const auto& [id, worker] : worker_map) {
            bool isActive = worker.isActive();
            std::string base_url = "http://" + worker.getIp() + ":" + worker.getPort();

            html << "<tr>";
            html << "<td><a href='" << base_url << "/view'>" << worker.getId() << "</a></td>";
            html << "<td>" << worker.getIp() << "</td>";
            html << "<td>" << worker.getPort() << "</td>";
            html << "<td>" << worker.getStubPort() << "</td>";
            html << "<td style='color:" << (isActive ? "green" : "red") << "'>"
                << (isActive ? "Active" : "Inactive") << "</td>";

            html << "<td><button onclick=\"act('restart','" << id << "')\">Restart</button></td>";
            html << "<td><button onclick=\"act('kill','"    << id << "')\">Kill</button></td>";

            html << "</tr>";
        }
        
        // Close the first table
        html << "</table>";

        // Second title and table: Frontend Load Balancer
        html << "<h2>Frontend Load Balancer</h2>";
        html << "<table border='1' cellpadding='6' cellspacing='0'>";
        html << "<tr><th>Host</th><th>Port</th><th>Status</th><th>Active Connections</th><th>Total \
            Requests</th><th>Last Heartbeat</th><th>CPU Usage</th><th>Memory Usage</th><th colspan='2'> \
            Control Panel</th></tr>";

        std::vector<ServerInfoProto> lbServers;
        {
            std::lock_guard<std::mutex> lock(lb_info_mutex_);
            if (load_balancer_info) {
                lbServers.assign(load_balancer_info->servers.begin(), load_balancer_info->servers.end());
            }
        }

        for (const auto& server : lbServers) {
            html << "<tr>";
            html << "<td>" << server.host() << "</td>";
            html << "<td>" << server.port() << "</td>";
            html << "<td style='color:" << (server.alive() ? "green" : "red") << "'>"
                << (server.alive() ? "Active" : "Inactive") << "</td>";
            html << "<td>" << server.active_connections() << "</td>";
            html << "<td>" << server.total_requests() << "</td>";
            html << "<td>" << formatTimestamp(server.last_heartbeat_ms()) << "</td>";
            html << "<td>" << server.cpu_usage() << "</td>";
            html << "<td>" << server.memory_usage() << "</td>";

            html << "<td><button onclick=\"killFrontend('" << server.port() << "')\">Kill</button></td>";
            html << "<td><button onclick=\"restartFrontend('" << server.port() << "')\">Restart</button></td>";
            html << "</tr>";
        }
        
        // Close the second table
        html << "</table>";

        html << R"(
            <script>
            function act(op, id) {
            fetch(`/${op}?id=` + id, { method: 'POST' })
                .then(resp => {
                if (!resp.ok) throw new Error('Failed Operation');
                location.reload();
                })
                .catch(err => alert(err));
            }
            
            function killFrontend(port) {
                fetch(`/kill_frontend?port=` + port, { method: 'POST' })
                    .then(resp => {
                    if (!resp.ok) throw new Error('Failed to kill frontend');
                    location.reload();
                    })
                    .catch(err => alert(err));
            }
            
            function restartFrontend(port) {
                if (!port) {
                    port = document.getElementById('frontendPort').value;
                    if (!port) {
                        alert('Please enter a frontend port');
                        return;
                    }
                }
                
                fetch(`/restart_frontend?port=` + port, { method: 'POST' })
                    .then(resp => {
                    if (!resp.ok) throw new Error('Failed to restart frontend');
                    location.reload();
                    })
                    .catch(err => alert(err));
            }
            </script>
            )";

        html << "</body></html>";

        res.setContentType("text/html");
        res.setBody(html.str());
    });

    server_->registerHandler("/restart", [this](const Request& req, Response& res, StoreClient& client) {
        std::string id = req.getParameter("id");
        if (id.empty()) {
            res.setStatus(http::BAD_REQUEST);
            res.setContentType("text/plain");
            res.setBody("Bad Request: Missing worker id");
            return;
        }
        restartWorker(id);

        res.setStatus(http::OK);
        res.setContentType("text/plain");
        res.setBody("");
    });

    server_->registerHandler("/kill", [this](const Request& req, Response& res, StoreClient& client) {
        std::string id = req.getParameter("id");
        if (id.empty()) {
            res.setStatus(http::BAD_REQUEST);
            res.setContentType("text/plain");
            res.setBody("Bad Request: Missing worker id");
            return;
        }
        killWorker(id);
        res.setStatus(http::OK);
        res.setContentType("text/plain");
        res.setBody("");
    });

    server_->registerHandler("/kill_frontend", [this](const Request& req, Response& res, StoreClient& client) {
        std::string port = req.getParameter("port");
        if (port.empty()) {
            res.setStatus(http::BAD_REQUEST);
            res.setContentType("text/plain");
            res.setBody("Bad Request: Missing frontend port");
            return;
        }
        killFrontend(port);
        res.setStatus(http::OK);
        res.setContentType("text/plain");
        res.setBody("");
    });

    server_->registerHandler("/restart_frontend", [this](const Request& req, Response& res, StoreClient& client) {
        std::string port = req.getParameter("port");
        if (port.empty()) {
            res.setStatus(http::BAD_REQUEST);
            res.setContentType("text/plain");
            res.setBody("Bad Request: Missing frontend port");
            return;
        }
        restartFrontend(port);
        res.setStatus(http::OK);
        res.setContentType("text/plain");
        res.setBody("");
    });

}

void KVS::Coordinator::startGRPCServer() {
    // Get gRPC port from environment variable, if not exist, use default calculation
    char* grpc_port_env = getenv("GRPC_PORT");
    std::string server_address;
    if (grpc_port_env != nullptr) {
        server_address = "0.0.0.0:" + std::string(grpc_port_env);
        std::cout << "Using GRPC_PORT from environment: " << grpc_port_env << std::endl;
    } else {
        server_address = "0.0.0.0:" + std::to_string(getGRPCPort(std::to_string(port_num)));
    }
    
    grpc::ServerBuilder builder;
    builder.AddListeningPort(server_address, grpc::InsecureServerCredentials());
    builder.RegisterService(this);
    std::unique_ptr<grpc::Server> server(builder.BuildAndStart());
    std::cout << "Coordinator server listening on " << server_address << std::endl;
    server->Wait();
}

Status KVS::Coordinator::Register(grpc::ServerContext *context, const RegisterReq *request, RegisterResp *response) {
    std::cout << "Got registerWorker request from: " << request->worker_id() << std::endl;
    std::string id = request->worker_id();
    std::string ip = request->ip();
    std::string port = request->port();
    std::string storage = request->storage();
    std::string stub_port = std::to_string(std::stoi(port) + 100);

    // Check if the worker node is in the blacklist
    {
        std::lock_guard<std::mutex> lock(killed_workers_lock);
        auto it = killed_workers.find(id);
        if (it != killed_workers.end()) {
            auto kill_time = kill_timestamps[id];
            auto now = std::chrono::steady_clock::now();
            auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - kill_time);
            
            if (elapsed < killed_block_time) {
                std::cout << "[BLOCKED] Worker " << id << " registration blocked (killed " 
                        << elapsed.count() << " seconds ago, block time is " 
                        << killed_block_time.count() << " seconds)" << std::endl;
                
                response->set_ok(false);
                return Status::OK;
            } else {
                // The blacklist time has passed, remove the worker node
                killed_workers.erase(it);
                kill_timestamps.erase(id);
                std::cout << "[ALLOWED] Worker " << id << " removed from blacklist, registration allowed" << std::endl;
            }
        }
    }

    {
        std::lock_guard<std::mutex> map_lock(worker_map_lock);
        auto it = worker_map.find(id);
        if (it == worker_map.end()) {
            worker_map.emplace(id, WorkerInfo(id, ip, port, stub_port, storage, true));
        } else {
            // Drop the old address in case the worker came back on a new port.
            hash_ring.removeNode(it->second.getIp() + ":" + it->second.getPort());
            it->second.setStatus(true);
            it->second.setLastPing(currentTimeMillis());
            it->second.setIp(ip);
            it->second.setPort(port);
        }
        hash_ring.addNode(ip + ":" + port);
        bumpRingVersion();
    }

    response->set_ok(true);
    return grpc::Status::OK;
}

Status KVS::Coordinator::Deregister(grpc::ServerContext *context, const DeregisterReq *request, DeregisterResp *response){
    std::string id = request->worker_id();
    std::lock_guard<std::mutex> map_lock(worker_map_lock);
    auto it = worker_map.find(id);
    if (it == worker_map.end()) {
        response->set_ok(false);
        return grpc::Status::CANCELLED;
    }
    std::string addr = it->second.getIp() + ":" + it->second.getPort();
    hash_ring.removeNode(addr);
    it->second.setStatus(false);
    bumpRingVersion();
    response->set_ok(true);
    return grpc::Status::OK;
}

Status KVS::Coordinator::Ping(grpc::ServerContext *context, const PingReq *request, PingResp *response){
    std::string id = request->worker_id();
    std::lock_guard<std::mutex> map_lock(worker_map_lock);
    auto it = worker_map.find(id);
    // An unknown or deregistered worker is told to register again.
    if (it == worker_map.end() || !it->second.isActive()) {
        response->set_alive(false);
        return grpc::Status::OK;
    }
    it->second.setLastPing(currentTimeMillis());
    response->set_alive(true);
    return grpc::Status::OK;
}

void KVS::Coordinator::restartWorker(const std::string& id) {
    std::string worker_port, storage;
    {
        std::lock_guard<std::mutex> map_lock(worker_map_lock);
        auto it = worker_map.find(id);
        if (it == worker_map.end()) {
            return;
        }
        worker_port = it->second.getPort();
        storage = it->second.getStorage();
    }

    // First use a gentler method to kill the worker node
    killWorker(id);
    // killWorker blacklists the id so a half-dead process cannot rejoin; the
    // fresh process started below must be allowed to register right away.
    {
        std::lock_guard<std::mutex> lock(killed_workers_lock);
        killed_workers.erase(id);
        kill_timestamps.erase(id);
    }
    
    // Wait to ensure the worker node has enough time to close
    std::cout << "[Debug] Waiting 1 extra second to ensure worker node has completely terminated..." << std::endl;
    std::this_thread::sleep_for(std::chrono::seconds(1));
    
    std::string coordinator_ip = "localhost";
    std::string cmd =
        "./run_worker.sh "   + worker_port +
        " " + coordinator_ip + ":" + std::to_string(port_num) +
        " "   + storage +
        " --verbose"
        " > " + storage + "/worker.log 2>&1 &";

    std::cout << "[Debug] Restarting worker node " << id << ", command: " << cmd << std::endl;
    std::system(cmd.c_str());
    
    // The new process marks itself active when it registers.
}

void KVS::Coordinator::killWorker(const std::string& id) {
    std::string port;
    {
        std::lock_guard<std::mutex> map_lock(worker_map_lock);
        auto it = worker_map.find(id);
        if (it == worker_map.end()) {
            return;
        }
        // Mark as inactive and take it out of the ring before it goes away
        it->second.setStatus(false);
        port = it->second.getPort();
        hash_ring.removeNode(it->second.getIp() + ":" + port);
        bumpRingVersion();
    }
    
    // First use pkill to send a normal termination signal SIGTERM (not SIGKILL)
    std::string pkill_cmd = "pkill -f \"worker -p " + port + " \"";
    std::cout << "[Debug] Terminating worker node " << id << ", command: " << pkill_cmd << std::endl;
    std::system(pkill_cmd.c_str());
    
    // Wait enough time for the worker node to execute the normal shutdown process
    std::cout << "[Debug] Waiting 2 seconds to ensure worker node completes shutdown process..." << std::endl;
    std::this_thread::sleep_for(std::chrono::seconds(2));
    
    // Check if the process is still running, if so, try using the kill_worker.sh script
    std::string check_cmd = "pgrep -f \"worker -p " + port + " \" > /dev/null";
    if (std::system(check_cmd.c_str()) == 0) {
        std::cout << "[Debug] Worker node still running, trying to use kill_worker.sh script..." << std::endl;
        std::string script_cmd = "./kill_worker.sh " + id;
        std::system(script_cmd.c_str());
    }
    
    // Add the worker node to the blacklist
    {
        std::lock_guard<std::mutex> lock(killed_workers_lock);
        killed_workers.insert(id);
        kill_timestamps[id] = std::chrono::steady_clock::now();
        std::cout << "[Kill] Worker node " << id << " has been added to blacklist for " 
                  << killed_block_time.count() << " seconds" << std::endl;
    }
}

void KVS::Coordinator::killFrontend(const std::string& port) {
    std::cout << "\n[IMPORTANT] Killing frontend on port " << port << std::endl;
    
    // directly modify the server status in the load balancer
    std::lock_guard<std::mutex> lock(lb_info_mutex_);
    if (load_balancer_info) {
        for (auto& server : load_balancer_info->servers) {
            try {
                if (server.port() == std::stoi(port)) {
                    // directly set to inactive
                    server.set_alive(false);
                    std::cout << "[Status] Marked server on port " << port << " as inactive" << std::endl;
                }
            } catch (const std::exception& e) {
                std::cerr << "[Error] Failed to parse port number: " << e.what() << std::endl;
            }
        }
    }
    
    // get the current working directory
    char cwd[1024];
    if (getcwd(cwd, sizeof(cwd)) != nullptr) {
        std::cout << "[Debug] Current working directory: " << cwd << std::endl;
    }
    
    // find all frontend server processes using the specified port
    std::string find_cmd = "ps aux | grep 'frontend.*-p " + port + "' | grep -v grep | awk '{print $2}'";
    std::cout << "[Debug] Finding all frontend processes using port " << port << ": " << find_cmd << std::endl;
    
    FILE* find_pipe = popen(find_cmd.c_str(), "r");
    if (find_pipe) {
        char pid_buffer[128];
        std::vector<std::string> pids;
        
        while (fgets(pid_buffer, sizeof(pid_buffer), find_pipe) != nullptr) {
            // remove the newline character
            pid_buffer[strcspn(pid_buffer, "\n")] = 0;
            if (strlen(pid_buffer) > 0) {
                pids.push_back(std::string(pid_buffer));
            }
        }
        pclose(find_pipe);
        
        std::cout << "[Debug] Found " << pids.size() << " frontend processes using port " << port << std::endl;
        
        // kill each found process
        for (const auto& pid : pids) {
            std::cout << "[Debug] Killing frontend process with PID: " << pid << std::endl;
            std::string kill_cmd = "kill -9 " + pid;
            std::system(kill_cmd.c_str());
        }
    }
    
    // dynamically determine the kill_frontend.sh script path
    std::string script_path = "./frontend/kill_frontend.sh";
    if (access(script_path.c_str(), F_OK) != 0) {
        script_path = "../frontend/kill_frontend.sh";
    }

    std::string kill_cmd = script_path + " " + port;
    std::cout << "[Debug] Executing: " << kill_cmd << std::endl;
    int result = std::system(kill_cmd.c_str());
    std::cout << "[Debug] kill_frontend.sh exit code: " << result << std::endl;
    
    // ensure process termination - using multiple methods
    std::cout << "[Debug] Using additional methods to ensure process termination" << std::endl;
    
    // use pkill to terminate processes (more precise pattern matching)
    std::string pkill_cmd = "pkill -9 -f \"frontend -p " + port + "( |$)\"";
    std::cout << "[Debug] Executing: " << pkill_cmd << std::endl;
    std::system(pkill_cmd.c_str());
    
    // terminate processes occupying the port
    std::string port_kill = "lsof -ti:" + port + " | xargs kill -9 2>/dev/null || true";
    std::cout << "[Debug] Executing: " << port_kill << std::endl;
    std::system(port_kill.c_str());
    
    // check if the port is free
    std::string check_port = "lsof -ti:" + port;
    std::cout << "[Debug] Checking if port is free: " << check_port << std::endl;
    
    FILE* pipe = popen(check_port.c_str(), "r");
    if (pipe) {
        char buffer[128];
        std::string result = "";
        while (!feof(pipe)) {
            if (fgets(buffer, 128, pipe) != nullptr)
                result += buffer;
        }
        pclose(pipe);
        
        if (result.empty()) {
            std::cout << "[Info] Port " << port << " is now free" << std::endl;
        } else {
            std::cerr << "[Warning] Port " << port << " is still in use by: " << result << std::endl;
        }
    }
    
    std::cout << "[Info] Frontend server on port " << port << " has been terminated" << std::endl;
    std::cout.flush();
}

void KVS::Coordinator::restartFrontend(const std::string& port) {
    // First terminate the frontend server
    killFrontend(port);
    
    // Increase wait time to ensure complete termination
    std::cout << "[Debug] Waiting for 1 second before restarting frontend" << std::endl;
    std::this_thread::sleep_for(std::chrono::seconds(1));
    
    // Specify the correct load balancer gRPC port
    int lb_port = 9100;
    std::cout << "[Debug] Using load balancer gRPC port: " << lb_port << std::endl;
    
    // Dynamically determine script path, first try relative to project root, then try relative to current (KVS) directory's parent
    std::string script_dir_path = "./frontend/";
    if (access(script_dir_path.c_str(), F_OK) != 0) {
        script_dir_path = "../frontend/";
    }

    int coord_port = port_num == 0 ? 8000 : port_num;
    std::string coordinator_ip = "localhost";
    // 用絕對/相對路徑執行腳本，並且傳遞負載均衡器端口
    std::string cmd = "cd "+script_dir_path + "&& bash ./run_frontend.sh" + " " + port + " " + coordinator_ip + ":" + std::to_string(coord_port) + " " + std::to_string(lb_port);
    std::cout << "[Debug] Restarting frontend on port " << port << " with command: " << cmd << std::endl;
    int result = std::system(cmd.c_str());
    std::cout << "[Debug] run_frontend.sh exit code: " << result << std::endl;
    
    // Confirm server has started
    std::cout << "[Debug] Waiting 2 seconds for server to start" << std::endl;
    std::this_thread::sleep_for(std::chrono::seconds(2));
    
    // Check if port is being used
    std::string check_port = "lsof -ti:" + port;
    FILE* pipe = popen(check_port.c_str(), "r");
    if (pipe) {
        char buffer[128];
        std::string result = "";
        while (!feof(pipe)) {
            if (fgets(buffer, 128, pipe) != nullptr)
                result += buffer;
        }
        pclose(pipe);
        
        if (!result.empty()) {
            std::cout << "[Info] Frontend server successfully restarted on port " << port << std::endl;
            
            // Immediately send a ServerPing to the load balancer to ensure its status is active
            try {
                std::string lb_addr;
                {
                    std::lock_guard<std::mutex> lock(lb_info_mutex_);
                    if (load_balancer_info) {
                        lb_addr = load_balancer_info->ip + ":" + std::to_string(lb_port);
                    }
                }

                if (!lb_addr.empty()) {
                    std::cout << "[Debug] Sending immediate ServerPing to load balancer at " << lb_addr << std::endl;
                    auto channel = grpc::CreateChannel(lb_addr, grpc::InsecureChannelCredentials());
                    auto stub = kvs::LoadBalancerService::NewStub(channel);

                    ServerPingReq ping_req;
                    ping_req.set_port(std::stoi(port));
                    ServerPingResp ping_resp;
                    ClientContext ping_ctx;
                    ping_ctx.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(3));
                    Status ping_status = stub->ServerPing(&ping_ctx, ping_req, &ping_resp);
                    if (ping_status.ok() && ping_resp.ok()) {
                        std::cout << "[Debug] Immediate ServerPing succeeded" << std::endl;
                    } else {
                        std::cerr << "[Warning] Immediate ServerPing failed: " << ping_status.error_message() << std::endl;
                    }
                } else {
                    std::cerr << "[Warning] load_balancer_info is null; cannot send immediate ServerPing." << std::endl;
                }
            } catch (const std::exception& e) {
                std::cerr << "[Exception] Failed to send immediate ServerPing: " << e.what() << std::endl;
            }
            
            std::lock_guard<std::mutex> lock(lb_info_mutex_);
            if (load_balancer_info) {
                bool serverFound = false;
                for (auto& server : load_balancer_info->servers) {
                    try {
                        if (server.port() == std::stoi(port)) {
                            // Directly set to active status and update heartbeat time
                            server.set_alive(true);
                            server.set_last_heartbeat_ms(std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::system_clock::now().time_since_epoch()).count());
                            serverFound = true;
                            std::cout << "[Status] Manually marked server on port " << port << " as active with updated heartbeat" << std::endl;
                            break;
                        }
                    } catch (const std::exception& e) {
                        std::cerr << "[Error] Failed to parse port number: " << e.what() << std::endl;
                    }
                }
                
                // If server not found, try to add a new one
                if (!serverFound) {
                    // Create a new server, assuming it's running locally
                    auto* new_server = new ServerInfoProto();
                    new_server->set_host("localhost");
                    new_server->set_port(std::stoi(port));
                    new_server->set_alive(true);
                    new_server->set_active_connections(0);
                    new_server->set_total_requests(0);
                    new_server->set_last_heartbeat_ms(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count());
                    new_server->set_cpu_usage(0.0);
                    new_server->set_memory_usage(0.0);
                    
                    // Add the new server to the load balancer
                    load_balancer_info->servers.push_back(*new_server);
                    delete new_server;
                    
                    std::cout << "[Status] Added new server on port " << port << " to load balancer" << std::endl;
                }
            } else {
                std::cerr << "[Warning] No load balancer info available, can't update server status" << std::endl;
            }
            
            std::cout << "[Debug] Testing if frontend can connect to load balancer on gRPC port " << lb_port << std::endl;
            std::string test_cmd = "curl -s -o /dev/null -w \"%{http_code}\" http://localhost:" + port + "/";
            FILE* test_pipe = popen(test_cmd.c_str(), "r");
            if (test_pipe) {
                char test_result[10] = {0};
                fgets(test_result, sizeof(test_result), test_pipe);
                pclose(test_pipe);
                std::cout << "[Debug] HTTP test result: " << test_result << std::endl;
            }
        } else {
            std::cerr << "[Warning] Frontend server may not have started properly on port " << port << std::endl;
        }
    }
}

std::vector<WorkerInfo> KVS::Coordinator::getWorkers() {
    std::vector<WorkerInfo> workers;
    workers.reserve(worker_map.size());
    for (auto& pair : worker_map) {
        workers.push_back(pair.second);
    }
    return workers;
}

void KVS::Coordinator::bumpRingVersion() {
    {
        std::lock_guard<std::mutex> v_lock(version_lock);
        hash_ring_version++;
    }
    // Promotions were made for the previous membership.
    std::lock_guard<std::mutex> lock(primary_cache_mutex);
    primary_cache.clear();
}

// Workers ping every 2 s; three missed pings mark a worker dead. A worker that
// is heard from again re-registers (Ping answers alive=false).
void KVS::Coordinator::checkInWorkerStatus() {
    long current_time = currentTimeMillis();
    std::lock_guard<std::mutex> lock(worker_map_lock);

    for (auto& [id, info] : worker_map) {
        if (info.isActive() && current_time - info.getLastPing() >= WORKER_TIMEOUT_MS) {
            std::cout << "[FAILURE] Worker " << id << " missed heartbeats, removing from ring" << std::endl;
            info.setStatus(false);
            hash_ring.removeNode(info.getIp() + ":" + info.getPort());
            bumpRingVersion();
        }
    }
}

void KVS::Coordinator::startCheckInThread() {
    std::thread ping_thread([this]() {
        while (true) {
            try {
                checkInWorkerStatus();
            } catch (const std::exception& e) {
                std::cerr << "Error: Failed to check worker liveness: " << e.what() << std::endl;
            }
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    });
    ping_thread.detach();
}

void KVS::Coordinator::fillClusterInfo(ClusterInfo& info) {
    std::lock_guard<std::mutex> map_lock(worker_map_lock);
    for (const auto& [id, worker] : worker_map) {
        if (worker.isActive()) {
            info.add_members(worker.getIp() + ":" + worker.getPort());
        }
    }
    {
        std::lock_guard<std::mutex> v_lock(version_lock);
        info.set_version(hash_ring_version);
    }
    info.set_vnode_factor(hash_ring.getVnodeFactor());
    info.set_replication_factor(REPLICATION_FACTOR);
}

// Pushes the membership whenever it changes, and every 10 s as a keepalive.
Status KVS::Coordinator::WatchClusterStatus(grpc::ServerContext *context, const Empty *request, ServerWriter<ClusterInfo>* writer) {
    long long sent_version = -1;
    auto last_sent = std::chrono::steady_clock::now();
    while (!context->IsCancelled()) {
        long long version;
        {
            std::lock_guard<std::mutex> v_lock(version_lock);
            version = hash_ring_version;
        }
        auto now = std::chrono::steady_clock::now();
        if (version != sent_version || now - last_sent >= std::chrono::seconds(10)) {
            ClusterInfo cluster_info;
            fillClusterInfo(cluster_info);
            if (!writer->Write(cluster_info)) break;
            sent_version = cluster_info.version();
            last_sent = now;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return grpc::Status::OK;
}

Status KVS::Coordinator::GetClusterStatus(grpc::ServerContext *context, const Empty *request, ClusterInfo *response) {
    fillClusterInfo(*response);
    return grpc::Status::OK;
}

Status KVS::Coordinator::RegisterLoadBalancer(grpc::ServerContext *context, const RegisterLoadBalancerReq *request, RegisterLoadBalancerResp *response) {
    std::string load_balancer_id = request->load_balancer_id();
    std::string ip = request->ip();
    std::string port = request->port();

    std::cout << "[Debug] RegisterLoadBalancer called with id: " << load_balancer_id 
              << ", ip: " << ip << ", port: " << port << std::endl;
              
    if (ip == "localhost" || ip == "127.0.0.1") {
        ip = coordinator_ip;
        std::cout << "[Debug] Converting localhost to: " << ip << std::endl;
    }

    if (verbose) {
        std::cout << "[LoadBalancer] Registering load balancer " << load_balancer_id << " at " << ip << ":" << port << std::endl;
    }

    load_balancer_info = std::make_shared<LoadBalancerInfo>(load_balancer_id, ip, port);
    
    std::cout << "[Debug] Created LoadBalancerInfo, stored at " << load_balancer_info.get() << std::endl;
    
    try {
        std::string lb_addr = load_balancer_info->ip + ":" + load_balancer_info->port;
        std::cout << "[Test] Testing connection to load balancer at: " << lb_addr << std::endl;
        
        auto channel = grpc::CreateChannel(lb_addr, grpc::InsecureChannelCredentials());
        auto stub = kvs::LoadBalancerService::NewStub(channel);
        
        Empty req;
        kvs::LoadBalancerInfo resp;
        ClientContext ctx;
        ctx.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
        
        Status status = stub->GetLoadBalancerInfo(&ctx, req, &resp);
        if (status.ok()) {
            std::cout << "[Test] Connection to load balancer successful! Found " 
                     << resp.servers_size() << " servers." << std::endl;
        } else {
            std::cerr << "[Test] Connection to load balancer failed: " 
                     << status.error_code() << " - " << status.error_message() << std::endl;
        }
    } catch (const std::exception& e) {
        std::cerr << "[Test] Exception testing load balancer connection: " << e.what() << std::endl;
    }

    response->set_ok(true);
    return Status::OK;
}

Status KVS::Coordinator::DeregisterLoadBalancer(grpc::ServerContext *context, const DeregisterLoadBalancerReq *request, DeregisterLoadBalancerResp *response) {
    std::string load_balancer_id = request->load_balancer_id();
    
    if (verbose) {
        std::cout << "[LoadBalancer] Deregistering load balancer " << load_balancer_id << std::endl;
    }

    load_balancer_info = nullptr;

    response->set_ok(true);

    return Status::OK;
}

void KVS::Coordinator::startLoadBalancerMonitorThread() {
    lb_monitor_thread_ = std::thread([this]() {
        while (true) {
            if (load_balancer_info) {
                try {
                    std::string lb_addr = load_balancer_info->ip + ":" + load_balancer_info->port;
                    std::cout << "[Debug] Trying to connect to load balancer at: " << lb_addr << std::endl;
                    
                    auto channel = grpc::CreateChannel(lb_addr, grpc::InsecureChannelCredentials());
                    auto stub = kvs::LoadBalancerService::NewStub(channel);
                    
                    Empty request;
                    kvs::LoadBalancerInfo response;
                    ClientContext context;
                    
                    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(10));
                    
                    Status status = stub->GetLoadBalancerInfo(&context, request, &response);
                    
                    if (status.ok()) {
                        // Update load balancer information
                        std::lock_guard<std::mutex> lock(lb_info_mutex_);
                        load_balancer_info->servers.clear();
                        for (int i = 0; i < response.servers_size(); i++) {
                            load_balancer_info->servers.push_back(response.servers(i));
                            std::cout << "[Debug] Added server: " << response.servers(i).host() 
                                      << ":" << response.servers(i).port() 
                                      << " (alive: " << (response.servers(i).alive() ? "yes" : "no") << ")" << std::endl;
                        }
                        std::cout << "[Debug] Successfully updated load balancer info with " 
                                  << response.servers_size() << " servers" << std::endl;
                    } else {
                        std::cerr << "[Error] Getting load balancer info failed: " 
                                  << status.error_code() << " - " << status.error_message() << std::endl;
                    }
                } catch (const std::exception& e) {
                    std::cerr << "[Exception] Load balancer monitor error: " << e.what() << std::endl;
                }
            } else {
                std::cout << "[Debug] No load balancer registered yet" << std::endl;
            }
            
            // Reduce check frequency to avoid too many RPC calls
            std::this_thread::sleep_for(std::chrono::seconds(5));
        }
    });
    
    lb_monitor_thread_.detach();
}

KVS::Coordinator::~Coordinator() {
    shutdown();
}

void KVS::Coordinator::promotePrimaryIfNeeded(const std::string& key) {
    // addr -> worker id for every active worker
    std::unordered_map<std::string, std::string> active;
    {
        std::lock_guard<std::mutex> map_lock(worker_map_lock);
        for (const auto& [id, worker] : worker_map) {
            if (worker.isActive()) active[worker.getIp() + ":" + worker.getPort()] = id;
        }
    }

    std::lock_guard<std::mutex> lock(primary_cache_mutex);
    auto it = primary_cache.find(key);
    if (it != primary_cache.end()) {
        bool still_active = false;
        for (const auto& [addr, id] : active) still_active |= (id == it->second);
        if (still_active) return;
        primary_cache.erase(it);
    }

    // Workers coordinate the rows they are replica 0 for on their own; only
    // promote explicitly when replica 0 is gone.
    std::vector<std::string> replicas = hash_ring.getReplicas(key, REPLICATION_FACTOR);
    for (const auto& replica_addr : replicas) {
        auto a = active.find(replica_addr);
        if (a == active.end()) continue;
        if (replica_addr == replicas[0] || sendPromoteRequest(a->second, key)) {
            primary_cache[key] = a->second;
            return;
        }
        std::cerr << "[PROMOTE] Failed to promote worker " << a->second
                  << " for key " << key << ", trying next candidate" << std::endl;
    }

    std::cerr << "[FAIL] No active replica found for key: " << key << std::endl;
}

bool KVS::Coordinator::sendPromoteRequest(const std::string& worker_id, const std::string& key) {
    std::string addr;
    {
        std::lock_guard<std::mutex> map_lock(worker_map_lock);
        auto it = worker_map.find(worker_id);
        if (it == worker_map.end()) {
            std::cerr << "[PROMOTE] No worker found for worker_id: " << worker_id << std::endl;
            return false;
        }
        // Note: here we need to use the gRPC port, not the HTTP port
        addr = it->second.getIp() + ":" + it->second.getStubPort();
    }
    std::cout << "[PROMOTE] Connecting to worker at: " << addr << std::endl;
    
    auto channel = grpc::CreateChannel(addr, grpc::InsecureChannelCredentials());
    auto stub = kvs::WorkerService::NewStub(channel);

    kvs::PromotePrimaryReq request;
    request.set_key(key);

    kvs::PromotePrimaryResp response;
    ClientContext context;
    
    // set timeout time
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));

    Status status = stub->PromotePrimary(&context, request, &response);
    if (status.ok() && response.ok()) {
        std::cout << "[PROMOTE] Successfully promoted primary for key: " << key << std::endl;
        return true;
    } else {
        std::cerr << "[PROMOTE] Failed to send promote request to worker " << worker_id 
                  << ": " << status.error_message() << std::endl;
        return false;
    }
}

void KVS::Coordinator::shutdown() {
    std::cout << "[SHUTDOWN] Coordinator clean up started..." << std::endl;
    server_->stop();
    // stop threads if not detached
    std::cout << "[SHUTDOWN] Server stopped, cleaning up worker map..." << std::endl;
    worker_map.clear();
    primary_cache.clear();
    std::cout << "[SHUTDOWN] Clean up complete." << std::endl;
}