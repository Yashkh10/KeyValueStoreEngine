# KeyValueStoreEngine (C++17 In-Memory Key-Value Store)

## Overview

`KeyValueStoreEngine` is a Redis-inspired, multi-threaded in-memory key-value store written in C++17 for Windows using Winsock2 (`ws2_32`) and the C++ standard library with zero external runtime dependencies.

It implements TCP socket multiplexing, dual-mode command parsing (RESP2-style arrays and inline text), TTL-based key expiration, channel-based Pub/Sub messaging, and asynchronous Append-Only File (AOF) persistence with startup replay. It is an educational systems-programming implementation rather than a drop-in replacement for Redis.

---

## Key Features

| Subsystem | Implemented Capability | Implementation Details |
|---|---|---|
| **Storage Engine** | In-memory key-value store | `std::unordered_map<std::string, CacheEntry>` with average O(1) lookup/insertion and `std::mutex` synchronization |
| **TTL Expiration** | Hybrid lazy + active expiration | Lazy expiry check on `GET`/`TTL` plus a background `cleanerThread` draining a versioned `std::priority_queue` min-heap |
| **Networking** | Multi-client TCP server | Single-threaded Winsock2 `select()` loop on port `6379` (configurable via CLI) with `TCP_NODELAY` and per-pass response batching |
| **Wire Protocol** | Partial RESP2 + inline text | Length-prefixed RESP array parser (`*N\r\n$len\r\n...`), pipelining, partial-frame buffering, and whitespace-delimited inline commands |
| **Pub/Sub** | Channel messaging | Bidirectional channel/client subscription registry (`SUBSCRIBE`, `UNSUBSCRIBE`, `PUBLISH`) with disconnect cleanup |
| **Persistence** | Async batched AOF + replay | Dedicated `writerThread` batching `set`, `setex`, and `del` mutations to `data.aof` every `100 ms` with startup replay |
| **Testing** | Automated CTest suite | Four C++17 test suites covering parser framing, unit behavior, concurrency stress, and live TCP integration |

---

## Architecture and Design Overview

The server uses a modular command-pattern architecture organized across three runtime threads:

```text
                       +-----------------------------+
TCP Clients ---------> |  Main Thread: Server::run() |
(Winsock2, select())   |  - accept / recv / send     |
                       |  - RESPParser / CommandParser|
                       |  - CommandFactory -> ICommand|
                       +--------------+--------------+
                                      |
               +----------------------+----------------------+
               |                                             |
               v                                             v
+------------------------------+              +-----------------------------+
| StorageEngine (std::mutex)   |              | PubSubManager (std::mutex)  |
| - unordered_map store        |              | - channelSubscribers map    |
| - versioned minHeap          |              | - clientChannels map        |
+------+---------------+-------+              +-----------------------------+
       |               |
       | 1s / notify   | append() (queueMutex)
       v               v
+--------------+  +----------------------------------+
| cleanerThread|  | Persistence::writerThread (100ms)|
| active TTL   |  | vector swap + writeBuffer -> AOF |
+--------------+  +----------------------------------+
```

### Project Structure

```text
src/
├── main.cpp                    # Entry point & optional [port] CLI validation
├── server/                     # Winsock2 select() loop, per-client buffers, CommandContext
├── parser/                     # RESPParser (byte-length framing) & CommandParser (inline)
├── protocol/                   # RESPSerializer (+simple, $bulk, -error)
├── commands/                   # CommandFactory & ICommand implementations (+ pubsub/)
├── storage/                    # StorageEngine, CacheEntry, Persistence (AOF)
├── pubsub/                     # PubSubManager subscription & broadcast registry
└── types/                      # CommandData struct
tests/
├── phase1_tests.cpp            # Parser framing, arity, SETEX order, AOF recovery regressions
├── unit_tests.cpp              # StorageEngine, TTL/heap, CommandParser, RESPSerializer, Persistence
├── concurrency_tests.cpp       # PubSubManager loopback tests & multi-threaded stress tests
└── tcp_integration_tests.cpp   # Multi-client TCP tests against an isolated server process
```

---

## Technologies Used

- **Language Standard:** C++17 (`CMAKE_CXX_STANDARD 17`, `CMAKE_CXX_EXTENSIONS OFF`)
- **Build System:** CMake (`>= 3.10`) with CTest
- **Compiler / Toolchain:** MSVC (Visual Studio 17 2022 / MSBuild) targeting Windows x64
- **Networking:** Windows Winsock2 (`<winsock2.h>`, `ws2_32`)
- **Standard Library Primitives:** `std::unordered_map`, `std::priority_queue`, `std::string_view`, `std::thread`, `std::mutex`, `std::condition_variable`, `std::atomic`, `std::chrono`, `std::fstream`
- **External Dependencies:** None

---

## Supported Redis Commands

All command names are case-insensitive. Commands outside this table return `"Invalid command"`.

| Command | RESP Syntax | Inline Syntax | Current Wire Response & Behavior |
|---|---|---|---|
| `SET` | `SET key value` | `SET key value...` | `+OK\r\n`. Overwrites any existing value and clears TTL. |
| `SETEX` | `SETEX key seconds value` | *(not supported inline)* | `+OK\r\n`. Requires `seconds > 0` (`<= INT_MAX`); returns `"Invalid command"` on bad arity or non-positive TTL. |
| `GET` | `GET key` | `GET key` | `$<len>\r\n<value>\r\n` if present and unexpired; `$-1\r\n` if missing or expired. |
| `DEL` | `DEL key` | `DEL key` | `$7\r\nDeleted\r\n` if key existed; `$-1\r\n` if absent *(returns bulk/null rather than Redis `:1`/`:0`)*. |
| `TTL` | `TTL key` | `TTL key` | Remaining whole seconds, `-1` (no expiry), or `-2` (missing/expired), serialized as a RESP bulk string *(not `:N\r\n`)*. |
| `SUBSCRIBE` | `SUBSCRIBE channel` | `SUBSCRIBE channel` | `+OK\r\n`. Subscribes the client socket to a single channel. |
| `UNSUBSCRIBE` | `UNSUBSCRIBE channel` | `UNSUBSCRIBE channel` | `+OK\r\n`. Unsubscribes the client socket from the specified channel. |
| `PUBLISH` | `PUBLISH channel message` | `PUBLISH channel message...` | `+OK\r\n` to publisher; delivers raw `<message>\r\n` frames to subscribed sockets. |
| `QUIT` | `QUIT` | `QUIT` | `+Bye\r\n`, then unsubscribes all channels and closes the client socket. |

> **Compatibility Note:** Standard Redis commands such as `PING`, `EXPIRE`, `PERSIST`, `KEYS`, `SCAN`, `AUTH`, `INCR`, transactions, and collection types (`LIST`, `HASH`, `SET`, `ZSET`) are **not** implemented.

---

## Networking and RESP Protocol Implementation

- **Socket Multiplexing (`src/server/Server.cpp`):** Uses a single-threaded `select()` loop over `readfds` with `TCP_NODELAY` enabled on accepted sockets. Per-client incoming bytes are buffered in `std::vector<std::string> buffers`.
- **Client Connection Limit:** Winsock's default `FD_SETSIZE` is `64` sockets (`1` listening socket + up to `63` concurrent client sockets).
- **RESP Parsing (`src/parser/RESPParser.cpp`):**
  - Triggered when the unconsumed buffer starts with `'*'`.
  - `RESPParser::parseFrameInto` reads array counts and `$<len>` bulk lengths strictly via `std::string_view` without `std::stoi` exceptions, verifies `\r\n` delimiters, and extracts exact byte slices (preserving embedded `\r\n` and `\0` bytes in RESP payloads).
  - Incomplete frames return `ParseStatus::Incomplete` and remain buffered until more bytes arrive; `*0\r\n` is consumed cleanly without wedging the buffer; malformed headers (`*abc`, `*-1`, `$-1`, oversized headers/lengths) clear the corrupt frame and reply `$15\r\nInvalid command\r\n`.
  - Pipelined commands in the same TCP read are processed sequentially via a read cursor `offset` and erased in a single pass.
- **Inline Parsing (`src/parser/CommandParser.cpp`):**
  - Triggered when the unconsumed buffer does not start with `'*'`.
  - Splits `\n`-terminated lines by ASCII whitespace (`std::stringstream >> word`), collapsing consecutive spaces inside multi-word `SET`/`PUBLISH` values, and does not parse `SETEX`.

---

## Storage Engine, TTL Expiration, and AOF Persistence

- **In-Memory Store (`src/storage/StorageEngine.cpp`):** Keys and `CacheEntry` structs (`value`, `steady_clock::time_point expiryTime`, `bool hasExpiry`, `uint64_t version`) are stored in `std::unordered_map<std::string, CacheEntry>` (pre-reserved to `1024` buckets at startup).
- **Hybrid TTL Expiration:**
  - **Lazy expiration:** `get()` and `ttl()` compare `steady_clock::now() >= expiryTime` under `mtx` and erase expired entries immediately.
  - **Active expiration:** `setWithTTL()` pushes `{expiryTime, key, version}` onto a min-heap (`std::priority_queue`) and notifies `cleanerThread`, which wakes every `1 second` (or on notification) to pop expired entries. Version numbers prevent stale heap nodes from deleting overwritten or re-inserted keys without O(n) heap removal.
- **AOF Persistence (`src/storage/Persistence.cpp`):**
  - `set`, `setex`, and successful `del` operations enqueue plain-text log records (`set <key> <value>`, `setex <key> <expiryEpochMillis> <value>`, `del <key>`) into `writeQueue`.
  - `writerThread` wakes every `100 ms` (or when transitioning from an empty queue), swaps `writeQueue` in O(1) into a batch vector, packs records into a `64 KiB` write buffer, and calls `outFile.write()` + `outFile.flush()`. On shutdown (`~Persistence()`), remaining queued commands are drained and flushed.
  - **Startup Recovery (`StorageEngine::recover()`):** Replays `data.aof` synchronously before `cleanerThread` starts, skipping truncated/malformed records, expired `setex` entries, and unrepresentable overflow timestamps.

---

## Multithreading and Concurrency

The engine runs three threads:

1. **Main / Server Thread (`Server::run`):** Owns the `select()` loop, client sockets/buffers, command parsing, dispatch, and synchronous command execution.
2. **TTL Cleaner Thread (`StorageEngine::cleanerThread`):** Periodically evicts expired entries from `store` and `minHeap` under `StorageEngine::mtx`.
3. **AOF Writer Thread (`Persistence::writerThread`):** Drains `Persistence::writeQueue` under `Persistence::queueMutex` and flushes batches to `data.aof`.

Synchronization boundaries:
- `StorageEngine::mtx` protects `store`, `minHeap`, and `nextVersion`; it is always released before `persistence.append(...)` acquires `queueMutex`.
- `PubSubManager::mtx` protects `channelSubscribers` and `clientChannels`; `publish()` snapshots subscriber sockets under `mtx` and releases `mtx` before calling Winsock `send()`.

---

## Performance Optimizations

Measured optimization passes implemented in the codebase include:

1. **Network & Framing Batching (`Server.cpp`, `RESPParser.cpp`):** Enabled `TCP_NODELAY` on accepted sockets, accumulated all replies from a single `handleClientData()` pass into a pre-reserved `outBuffer` for a single `send()`, replaced per-command `erase(0, ...)` buffer shifts with cursor advancement, and removed per-`recv()` `4 KB` `memset`.
2. **Zero-Copy Header Parsing & Move Semantics (`RESPParser.cpp`, `CommandFactory.cpp`, `src/commands/*`):** Parsed RESP header integers via `std::string_view`, reused token vectors and `CommandData` across pipelined frames via `parseFrameInto()`, and moved `std::string` arguments into `ICommand` constructors.
3. **AOF Queue & File Write Batching (`Persistence.cpp`, `StorageEngine.cpp`):** Replaced `std::queue` (`std::deque`) with `std::vector` + O(1) `swap(batch)`, suppressed redundant `cv.notify_one()` wakeups when the queue is already non-empty, pre-reserved AOF record strings, and switched from per-line `outFile << cmd << '\n'` formatting to single-buffer `outFile.write()`.

---

## Benchmark Results

The measurements below were captured against this implementation using the official Docker-based `redis-benchmark` client targeting `127.0.0.1:6379`.

- **Configuration:** `100,000` requests, `50` concurrent clients, `3`-byte payload, Docker-based official `redis-benchmark` client, target `127.0.0.1:6379`.
- **Scope Note:** These results measure this implementation under the stated setup; they are **not** a comparison against official Redis server performance. Throughput and latency depend on hardware, operating system, workload, and configuration.

| Command | Throughput (requests/sec) | Average Latency (ms) | P50 (ms) | P95 (ms) | P99 (ms) |
|---|---:|---:|---:|---:|---:|
| `SET` | 19,790.22 | 2.489 | 2.303 | 4.791 | 6.423 |
| `GET` | 19,607.84 | 2.512 | 2.375 | 4.599 | 6.031 |

---

## Build Instructions

### Prerequisites

- Windows (uses Winsock2 `ws2_32`)
- C++17-compatible compiler (tested with MSVC / Visual Studio 17 2022 Build Tools)
- CMake `>= 3.10`

### Configure and Build (Debug & Release)

```powershell
cmake -S . -B build
cmake --build build --config Debug
cmake --build build --config Release
```

---

## How to Run the Server

Start the server on the default port (`6379`) or specify a custom TCP port (`1..65535`):

```powershell
# Default port 6379
.\build\Release\KeyValueStoreEngine.exe

# Custom port (e.g., 16379)
.\build\Release\KeyValueStoreEngine.exe 16379
```

`data.aof` is created and replayed in the server's current working directory.

---

## How to Connect Using `redis-cli`

Once the server is running on `127.0.0.1:6379`, connect with `redis-cli` and run supported commands:

```bash
redis-cli -h 127.0.0.1 -p 6379
```

Example session:

```text
127.0.0.1:6379> SET user:1 alice
OK
127.0.0.1:6379> GET user:1
"alice"
127.0.0.1:6379> SETEX session:1 30 active
OK
127.0.0.1:6379> TTL session:1
"29"
127.0.0.1:6379> DEL user:1
"Deleted"
127.0.0.1:6379> QUIT
Bye
```

*(Note: `PING` is not implemented, so non-interactive tools that send `PING` on startup may report an invalid-command response.)*

---

## How to Run Official `redis-benchmark`

Run official `redis-benchmark` restricted to supported `-t set,get` commands (with `-c <= 63` due to Winsock's `FD_SETSIZE = 64` limit):

```bash
# Local redis-benchmark
redis-benchmark -h 127.0.0.1 -p 6379 -t set,get -c 50 -n 100000 -d 3
```

Using Docker on Windows against the host server:

```powershell
docker run --rm redis:alpine redis-benchmark -h host.docker.internal -p 6379 -t set,get -c 50 -n 100000 -d 3
```

*(Avoid running `redis-benchmark` without `-t set,get`, as its default test suite sends unsupported commands such as `PING`, `INCR`, `LPUSH`, `HSET`, `SADD`, `ZADD`, and `MSET`.)*

---

## Automated Testing

The CMake configuration includes four CTest suites using C++17 and Winsock2 with no external test framework dependencies:

| Suite | Source | What It Validates |
|---|---|---|
| `phase1_tests` | `tests/phase1_tests.cpp` | RESP array framing, embedded CRLF, partial/pipelined consumption, `*0`/invalid RESP handling, `CommandFactory` arity & TTL validation, `SETEX key seconds value` order, and AOF recovery validation |
| `unit_tests` | `tests/unit_tests.cpp` | `StorageEngine` CRUD/overwrite/`DEL`/`TTL`, lazy & background `cleanerThread` expiration, versioned min-heap invalidation, concurrent access, `recover()` timestamp-overflow protection, `CommandParser`, `RESPSerializer`, `Persistence` flush-on-destruct, and `RESPParser` binary `\0`/64 KiB chunk boundaries |
| `concurrency_tests` | `tests/concurrency_tests.cpp` | `PubSubManager` unit behavior over ephemeral Winsock loopback sockets and bounded multi-threaded stress for `PubSubManager`, `StorageEngine`, `cleanerThread`, and `Persistence::writerThread` |
| `tcp_integration_tests` | `tests/tcp_integration_tests.cpp` | Live end-to-end TCP tests against an isolated `KeyValueStoreEngine.exe` process on an ephemeral port (simultaneous clients, cross-client `SET`/`GET`/`SETEX`, partial RESP delivery, pipelining, Pub/Sub delivery, abrupt/mid-frame disconnects + `QUIT`, and malformed-then-valid recovery) |

### Build and Run All Tests

```powershell
# Configure
cmake -S . -B build

# Debug build + CTest
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure

# Release build + CTest
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

---

## Project Limitations and Future Improvements

- **Connection Scaling (`FD_SETSIZE = 64`):** `Server::run()` uses Winsock `select()` with default `FD_SETSIZE = 64` (capping simultaneous clients at 63). Migrating to `WSAPoll` or Windows IOCP would remove this ceiling.
- **RESP2 Protocol Gaps:** `TTL` and `DEL` return bulk strings instead of RESP integers (`:N\r\n`), errors return bulk strings instead of `-ERR ...`, Pub/Sub `PUBLISH` sends raw `\r\n` frames rather than RESP arrays, and `Server::sendResponse` switches on literal strings (`"OK"`, `"Bye"`, `"Data not found"`), which collides if those exact strings are stored as values.
- **Inline Parser Gaps:** `CommandParser` does not support `SETEX` inline and collapses consecutive spaces inside multi-word values.
- **AOF Durability & Compaction:** `Persistence` uses `\n`-delimited plain text (values containing `\n` corrupt AOF replay), flushes to the OS page cache via `std::ofstream::flush()` rather than `FlushFileBuffers`, and does not perform AOF rewriting/compaction.
- **Graceful Shutdown & Missing Commands:** `Server::run()` loops indefinitely without a `SHUTDOWN` command or console control handler (`SIGINT`/`CTRL_C_EVENT`), and baseline commands such as `PING`, `EXPIRE`, and `PERSIST` are not yet implemented.

---

## License

This project is intended for educational and portfolio purposes.
