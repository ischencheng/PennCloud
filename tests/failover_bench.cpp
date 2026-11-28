// Load generator for tests/failover_bench.py.
//
// Closed-loop load through the real StoreClient: one thread per row, each
// doing put then get with a short pause. Every op is logged as
//   op,row,start_ms,end_ms,status
// status: 1 = ok, 0 = failed, 2 = get returned an older value (stale read).
//
// usage: failover_bench <coord_host> <coord_port> <rows> <seconds> <pause_ms> <out.csv>
#include "store_client.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

static long long nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

int main(int argc, char** argv) {
    if (argc != 7) {
        std::fprintf(stderr, "usage: %s <coord_host> <coord_port> <rows> <seconds> <pause_ms> <out.csv>\n", argv[0]);
        return 2;
    }
    const std::string host = argv[1];
    const int port = std::stoi(argv[2]);
    const int rows = std::stoi(argv[3]);
    const long long endAt = nowMs() + std::stoll(argv[4]) * 1000;
    const int pauseMs = std::stoi(argv[5]);

    std::vector<std::vector<std::string>> logs(rows);
    std::vector<std::thread> threads;
    for (int t = 0; t < rows; ++t) {
        threads.emplace_back([&, t] {
            StoreClient client(host, port);
            const std::string row = "bench:" + std::to_string(t);
            auto& log = logs[t];
            char line[160];
            for (long long seq = 1; nowMs() < endAt; ++seq) {
                const std::string val = std::to_string(seq);
                long long s = nowMs();
                bool ok = client.put(row, "v", val);
                long long e = nowMs();
                std::snprintf(line, sizeof(line), "put,%s,%lld,%lld,%d", row.c_str(), s, e, ok ? 1 : 0);
                log.emplace_back(line);

                s = nowMs();
                std::string got = client.get(row, "v");
                e = nowMs();
                int status = 0;
                if (got == val) status = 1;
                else if (!got.empty() && !ok) status = 1;   // put failed, older value is expected
                else if (!got.empty()) status = 2;
                std::snprintf(line, sizeof(line), "get,%s,%lld,%lld,%d", row.c_str(), s, e, status);
                log.emplace_back(line);

                if (pauseMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(pauseMs));
            }
        });
    }
    for (auto& th : threads) th.join();

    std::ofstream out(argv[6]);
    out << "op,row,start_ms,end_ms,status\n";
    for (const auto& log : logs)
        for (const auto& l : log) out << l << "\n";
    return 0;
}
