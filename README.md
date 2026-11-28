# PennCloud

A small cloud service written in C++17 and gRPC: a replicated key-value store, and
on top of it a web drive and webmail behind a load balancer.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/architecture-dark.svg">
  <img alt="Architecture: the load balancer redirects browsers to a frontend; frontends ask the coordinator for a row's replicas and send reads and writes to its primary, which copies each write to two backups" src="docs/architecture.svg">
</picture>

## Architecture

| Component | Port | Role |
|---|---|---|
| Load balancer | 9000 (gRPC 9100) | Sends each new browser to a live frontend with a 302 redirect, round robin. Frontends report to it every 5 s. |
| Frontend servers | 9001, 9002 | Serve the web app: accounts, a drive with folders, and webmail. Sessions live in the store, so any frontend can serve any user. |
| SMTP server | 2500 | Takes mail from the frontends and from outside, writes it to inboxes in the store, and relays the rest to outside mail servers. |
| Coordinator | 8000 (gRPC 8100) | Tracks workers by heartbeat, owns the hash ring, tells clients which workers hold a row, and serves the admin console. |
| Workers | 8001–8003 (gRPC 8101–8103) | Hold the data in memory, with a write-ahead log and checkpoints on disk. Each row lives on 3 workers, one of which is its primary. |

### How a request flows

1. A browser's first visit goes to the load balancer, which redirects it to a
   live frontend. Later requests go to that frontend directly.
2. The frontend asks the coordinator which workers hold the row it needs, and
   caches the answer.
3. A write goes to the row's primary. The primary appends it to its log, copies
   it to both backups, and replies once a majority of the live replicas has it.
   A read goes to the primary, or to a backup if the primary is down.
4. When a worker misses heartbeats for 6 s, the coordinator drops it from the
   ring and sends the new ring to every worker. A backup of each of its rows
   becomes the primary, and clients whose requests failed ask the coordinator
   again.
5. When the worker restarts, it reloads its checkpoint and log, registers
   again, and catches up on the writes it missed from its peers.

### Data model

The store holds rows of columns, as in Bigtable, and supports `put`, `get`,
`cput` (put only if the current value matches) and `delete`. The app maps onto
it like this:

| Data | Rows |
|---|---|
| Accounts, sessions | `users:<name>`, `sessions:<id>` |
| Drive | one row per folder listing its children, one per file with its metadata, file contents in 1 MB chunk rows |
| Mail | one row per mailbox with a column per message, and an index row with the inbox, sent and trash lists |

Shared lists (folder contents, mail indexes, storage usage) are updated with
`cput` in a retry loop, so two frontends never overwrite each other's changes.

## Design notes

- **One order per row.** The primary handles the writes to each row one at a
  time, so the backups apply them in the same order it did.
- **Majority of the live replicas.** Because the majority is counted over the
  replicas the coordinator sees alive, writes keep working with one replica
  left. The cost is that a network partition could leave two primaries for a
  row, since there is no fencing.
- **Recovery without stale reads.** Each worker writes a checkpoint every 5 s
  and logs every write in between. A restarted worker streams snapshots from
  its peers; writes that arrive meanwhile are recorded and applied to each
  snapshot before it is installed, so a read never sees a value move backwards.
- **Web tier on raw sockets.** The HTTP/1.1 server runs a thread per
  connection, hashes passwords with PBKDF2, and puts only the session id in a
  cookie. The load balancer probes each frontend besides reading its
  heartbeats.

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

`start_all.sh` starts every process in the architecture table: the
coordinator, three workers, the load balancer, two frontends and the SMTP
server.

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
