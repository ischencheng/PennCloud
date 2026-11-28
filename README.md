# PennCloud

A small cloud service written in C++17 and gRPC: a replicated key-value store, and
on top of it a web drive and webmail behind a load balancer.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/architecture-dark.svg">
  <img alt="Architecture: the load balancer redirects browsers to a frontend; frontends ask the coordinator for a row's replicas and send reads and writes to its primary, which copies each write to two backups" src="docs/architecture.svg">
</picture>

## Highlights

- **Sharded, replicated storage.** Rows are spread over a consistent hash ring
  with 3 replicas each. The row's primary orders its writes, logs them, and
  copies them to the backups before it acknowledges. A write needs a majority
  of the live replicas. Conditional puts (CPUT) give the frontend atomic updates.
- **Coordinator.** Workers send heartbeats every 2 s. A worker that stays silent
  for 6 s is dropped from the ring, a backup of each of its rows becomes the
  primary, and the new ring is streamed to every worker. Clients ask the
  coordinator for a row's replicas and cache the answer.
- **Crash recovery.** Each worker keeps a write-ahead log and periodic
  checkpoints. A restarted worker reloads them, then streams snapshots from its
  peers to catch up on the writes it missed. Writes that arrive during the
  catch-up are kept and applied on top of each snapshot.
- **Web tier on raw sockets.** A multithreaded HTTP/1.1 server with sessions
  and PBKDF2 password hashing, a load balancer that health-checks the frontends,
  a drive (upload, download, folders, rename and move), webmail, and an SMTP
  server that receives and relays outside mail.

## Failover under load

`make bench` runs 48 client threads (one row each, put then read back) against
3 workers, kills one worker with SIGKILL, and restarts it 20 s later. Results
over 12 trials in one Docker container on a laptop:

| | |
|---|---|
| Coordinator drops the dead worker | 5.1–7.0 s |
| Writes to the rows it led are blocked for | 5.3–7.4 s (median 6.3 s) |
| Slowest read on those rows while it is down | 53 ms |
| Slowest write on other rows while it is down | 224 ms |
| Failed requests, stale reads | 0 and 0, out of 2.3M |

The write stall is set by failure detection, a 6 s heartbeat timeout checked
every 2 s. Reads never stall, since every replica can serve them.

## Quick start

Docker has every dependency (Ubuntu 24.04, gRPC, Protobuf, Boost, OpenSSL):

```bash
docker build -t penncloud-dev docker/
docker run --rm -it -v "$PWD":/src -w /src -p 8000:8000 -p 9000-9002:9000-9002 penncloud-dev
# inside the container
make -j && bash start_all.sh
```

Then open `http://localhost:9000` for the app and `http://localhost:8000/admin`
for the admin console. `bash kill_all.sh` stops everything and keeps the data;
`bash kill_all.sh --clean` also deletes it.

To build natively, install `pkg-config protobuf grpc boost openssl curl`
(Homebrew) or `build-essential pkg-config protobuf-compiler protobuf-compiler-grpc
libprotobuf-dev libgrpc++-dev libboost-filesystem-dev libssl-dev
libcurl4-openssl-dev` (apt), then run `make`.

`start_all.sh` starts:

| Process | Port |
|---|---|
| Coordinator | 8000 (gRPC 8100) |
| 3 workers | 8001–8003 (gRPC 8101–8103) |
| Load balancer | 9000 |
| 2 frontends | 9001–9002 |
| SMTP server | 2500 |

## Tests

```bash
make test                   # unit tests: encoding, templates, auth, mail parsing, tablet, hash ring
python3 tests/e2e_test.py   # end-to-end suite on a fresh cluster
make bench                  # the failover benchmark above, about 6 minutes
```

The end-to-end suite covers accounts, the drive, webmail and raw SMTP, the
load balancer, worker crashes with recovery, and a full cluster restart.

## Layout

```
KVS/              coordinator, worker, tablet, hash ring, proto/kvs.proto
frontend/server/  HTTP server, load balancer, store client, drive, auth, mail
frontend/templates/
webmail/          SMTP server
tests/            unit, end-to-end and failover tests
docker/           build image
```

## Background

PennCloud started as a four-person team project for CIS 5050 (Software Systems)
at the University of Pennsylvania in spring 2025.
