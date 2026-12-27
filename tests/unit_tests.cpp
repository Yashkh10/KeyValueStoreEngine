#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "../src/parser/CommandParser.h"
#include "../src/parser/RESPParser.h"
#include "../src/protocol/RESPSerializer.h"
#include "../src/storage/Persistence.h"
#include "../src/storage/StorageEngine.h"

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
        ++g_failures;
    }
}

// =========================================================
// Task A: StorageEngine Tests
// =========================================================

void testStorageEngineBasicAndOverwriteAndDel() {
    const std::string aofPath = "unit_test_storage_basic.aof";
    std::remove(aofPath.c_str());

    {
        StorageEngine storage(aofPath);

        // Missing key
        expect(storage.get("missing") == "Data not found", "Missing key should return Data not found");
        expect(storage.ttl("missing") == -2, "Missing key TTL should be -2");
        expect(!storage.del("missing"), "Deleting missing key should return false");

        // SET & GET
        storage.set("k1", "v1");
        expect(storage.get("k1") == "v1", "GET should return stored value v1");
        expect(storage.ttl("k1") == -1, "Persistent key TTL should be -1");

        // Overwrite existing key
        storage.set("k1", "v2");
        expect(storage.get("k1") == "v2", "Overwrite should update value to v2");

        // Overwrite TTL key with persistent SET clears expiry
        storage.setWithTTL("k_ttl", "temp", 5);
        expect(storage.ttl("k_ttl") >= 1 && storage.ttl("k_ttl") <= 5, "Initial TTL should be within (0, 5]");
        storage.set("k_ttl", "perm");
        expect(storage.get("k_ttl") == "perm", "Overwrite TTL key should update value");
        expect(storage.ttl("k_ttl") == -1, "Overwriting TTL key with SET should clear expiry");

        // DEL existing key
        expect(storage.del("k1"), "DEL existing key should return true");
        expect(storage.get("k1") == "Data not found", "Deleted key should not be found");
        expect(storage.ttl("k1") == -2, "Deleted key TTL should be -2");
        expect(!storage.del("k1"), "Second DEL on same key should return false");
    }

    std::remove(aofPath.c_str());
}

void testStorageEngineLazyAndCleanerTTLExpiration() {
    const std::string aofPath = "unit_test_storage_ttl.aof";
    std::remove(aofPath.c_str());

    {
        StorageEngine storage(aofPath);

        // Deterministic lazy expiration on zero/negative TTL before cleanerThread wakes
        storage.setWithTTL("lazy_zero", "v0", 0);
        expect(storage.get("lazy_zero") == "Data not found", "Zero-TTL key should expire lazily on immediate GET");

        storage.setWithTTL("lazy_neg", "vn", -2);
        expect(storage.ttl("lazy_neg") == -2, "Negative-TTL key should expire lazily on immediate TTL");

        // Active background cleanerThread expiration (1s loop)
        storage.setWithTTL("active_1s", "v_active", 1);
        expect(storage.get("active_1s") == "v_active", "1s TTL key should be readable immediately");

        std::this_thread::sleep_for(std::chrono::milliseconds(1350));
        expect(storage.ttl("active_1s") == -2, "1s TTL key should be expired after 1.35s");
        expect(storage.get("active_1s") == "Data not found", "Expired key should return Data not found");
    }

    std::remove(aofPath.c_str());
}

void testStorageEngineVersionedHeapInvalidation() {
    const std::string aofPath = "unit_test_storage_heap_version.aof";
    std::remove(aofPath.c_str());

    {
        StorageEngine storage(aofPath);

        // Case 1: Replace 1s TTL key with newer 5s TTL key
        storage.setWithTTL("k_newer", "old", 1);
        storage.setWithTTL("k_newer", "new", 5);

        // Case 2: Replace 1s TTL key with persistent key
        storage.setWithTTL("k_persist", "ephemeral", 1);
        storage.set("k_persist", "permanent");

        // Case 3: Delete 1s TTL key then re-insert persistent key
        storage.setWithTTL("k_readd", "first", 1);
        expect(storage.del("k_readd"), "DEL before re-insert should succeed");
        storage.set("k_readd", "second");

        // Wait past original 1s expiry so cleanerThread pops stale HeapNodes
        std::this_thread::sleep_for(std::chrono::milliseconds(1350));

        expect(storage.get("k_newer") == "new", "Stale HeapNode must not evict newer TTL version");
        expect(storage.ttl("k_newer") >= 1 && storage.ttl("k_newer") <= 5, "Newer TTL should remain active");

        expect(storage.get("k_persist") == "permanent", "Stale HeapNode must not evict persistent overwrite");
        expect(storage.ttl("k_persist") == -1, "Persistent overwrite must have TTL -1");

        expect(storage.get("k_readd") == "second", "Stale HeapNode must not evict re-inserted key");
    }

    std::remove(aofPath.c_str());
}

void testStorageEngineConcurrentAccess() {
    const std::string aofPath = "unit_test_storage_concurrent.aof";
    std::remove(aofPath.c_str());

    {
        StorageEngine storage(aofPath);

        constexpr int kThreads = 4;
        static constexpr int kOpsPerThread = 400;
        std::vector<std::thread> workers;
        workers.reserve(kThreads);

        for (int t = 0; t < kThreads; ++t) {
            workers.emplace_back([&storage, t]() {
                for (int i = 0; i < kOpsPerThread; ++i) {
                    const std::string key = "ck_" + std::to_string(i % 20);
                    switch ((i + t) % 5) {
                        case 0:
                            storage.set(key, "val_" + std::to_string(t));
                            break;
                        case 1:
                            storage.setWithTTL(key, "ttl_" + std::to_string(t), 1 + (i % 3));
                            break;
                        case 2:
                            (void)storage.get(key);
                            break;
                        case 3:
                            (void)storage.ttl(key);
                            break;
                        case 4:
                            (void)storage.del(key);
                            break;
                    }
                }
            });
        }

        for (auto& w : workers) {
            w.join();
        }

        // Verify engine remains responsive after concurrent stress
        storage.set("post_stress", "ok");
        expect(storage.get("post_stress") == "ok", "StorageEngine should remain consistent after concurrent stress");
    }

    std::remove(aofPath.c_str());
}

void testStorageEngineRecoverHugeTimestampOverflow() {
    const std::string aofPath = "unit_test_recover_overflow.aof";
    std::remove(aofPath.c_str());

    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const long long validFutureMs = nowMs + 60000;

    {
        std::ofstream out(aofPath);
        // Exceeds MSVC 100-ns system_clock::time_point range (LLONG_MAX / 10000 ~= 9.22e14)
        out << "setex huge_llmax 9223372036854775807 val1\n";
        out << "setex huge_wrap 922337203685478 val2\n";
        out << "setex valid_key " << validFutureMs << " ok_val\n";
    }

    {
        StorageEngine storage(aofPath);
        expect(storage.get("huge_llmax") == "Data not found",
               "Overflowing LLONG_MAX AOF timestamp must be safely rejected");
        expect(storage.get("huge_wrap") == "Data not found",
               "Unrepresentable huge AOF timestamp must be safely rejected");
        expect(storage.get("valid_key") == "ok_val",
               "Valid setex alongside huge timestamps must still recover");
        expect(storage.ttl("valid_key") > 0, "Valid recovered setex must have positive TTL");
    }

    std::remove(aofPath.c_str());
}

// =========================================================
// Task B: CommandParser Tests (Inline Text Mode)
// =========================================================

void testCommandParser() {
    // Valid commands & case handling
    {
        auto r = CommandParser::parse("GeT mykey");
        expect(r.operation == "get" && r.args.size() == 1 && r.args[0] == "mykey", "Inline GET case handling");

        r = CommandParser::parse("dEl mykey");
        expect(r.operation == "del" && r.args.size() == 1 && r.args[0] == "mykey", "Inline DEL");

        r = CommandParser::parse("tTl mykey");
        expect(r.operation == "ttl" && r.args.size() == 1 && r.args[0] == "mykey", "Inline TTL");

        r = CommandParser::parse("QuIt");
        expect(r.operation == "quit" && r.args.empty(), "Inline QUIT");

        r = CommandParser::parse("QUIT extra_ignored");
        expect(r.operation == "quit" && r.args.empty(), "Inline QUIT ignores extra args");

        r = CommandParser::parse("sUbScRiBe news");
        expect(r.operation == "subscribe" && r.args.size() == 1 && r.args[0] == "news", "Inline SUBSCRIBE");

        r = CommandParser::parse("uNsUbScRiBe news");
        expect(r.operation == "unsubscribe" && r.args.size() == 1 && r.args[0] == "news", "Inline UNSUBSCRIBE");
    }

    // Values containing spaces (note: stringstream >> word collapses multiple spaces to single spaces)
    {
        auto r = CommandParser::parse("sEt greeting hello   world  !");
        expect(r.operation == "set" && r.args.size() == 2 && r.args[0] == "greeting" && r.args[1] == "hello world !",
               "Inline SET joins multi-word values with single spaces");

        r = CommandParser::parse("PuBlIsH ch1 msg   body");
        expect(r.operation == "publish" && r.args.size() == 2 && r.args[0] == "ch1" && r.args[1] == "msg body",
               "Inline PUBLISH joins multi-word message with single spaces");
    }

    // Invalid, empty, missing args, extra args, and inline/RESP divergence (SETEX unsupported inline)
    const std::vector<std::string> invalidInputs = {
        "",
        "   \t   ",
        "unknowncmd arg",
        "ping",
        "setex mykey 10 myval", // Documented inline vs RESP difference: inline CommandParser rejects setex
        "get",
        "get k1 k2",
        "del",
        "del k1 k2",
        "ttl",
        "ttl k1 k2",
        "set",
        "set k1",
        "subscribe",
        "subscribe c1 c2",
        "unsubscribe",
        "unsubscribe c1 c2",
        "publish",
        "publish ch1"
    };

    for (const auto& input : invalidInputs) {
        auto r = CommandParser::parse(input);
        expect(r.operation == "invalid" && r.args.empty(),
               "CommandParser should return invalid for: [" + input + "]");
    }
}

// =========================================================
// Task C: RESPSerializer Tests
// =========================================================

void testRESPSerializer() {
    expect(RESPSerializer::simpleString("OK") == "+OK\r\n", "Simple string OK framing");
    expect(RESPSerializer::simpleString("") == "+\r\n", "Empty simple string framing");

    expect(RESPSerializer::bulkString("hello") == "$5\r\nhello\r\n", "Bulk string hello framing");
    expect(RESPSerializer::bulkString("") == "$0\r\n\r\n", "Empty bulk string framing");
    expect(RESPSerializer::bulkString("a\r\nb") == "$4\r\na\r\nb\r\n", "Bulk string with CRLF framing");

    expect(RESPSerializer::error("ERR bad") == "-ERR bad\r\n", "Error string framing");
    expect(RESPSerializer::error("") == "-\r\n", "Empty error string framing");
    // Note: RESPSerializer does not implement nullBulkString(); Server::sendResponse emits "$-1\r\n" directly.
}

// =========================================================
// Task D: Persistence Tests
// =========================================================

void testPersistenceLifecycleAndRecovery() {
    const std::string aofPath = "unit_test_persistence.aof";
    const std::string missingPath = "unit_test_persistence_does_not_exist.aof";
    std::remove(aofPath.c_str());
    std::remove(missingPath.c_str());

    // Missing AOF file returns empty vector safely
    {
        Persistence missing(missingPath);
        expect(missing.load().empty(), "Loading missing/empty AOF should return empty vector");
    }
    std::remove(missingPath.c_str());

    // Append, queue draining, and flush-on-destruction without waiting 100ms
    constexpr int kCount = 250;
    {
        Persistence p(aofPath);
        for (int i = 0; i < kCount; ++i) {
            p.append("set k" + std::to_string(i) + " v" + std::to_string(i));
        }
    } // ~Persistence() must drain writeQueue and flush to disk

    {
        Persistence reader(aofPath);
        auto loaded = reader.load();
        expect(loaded.size() == static_cast<size_t>(kCount),
               "Flush-on-destruction must persist all 250 queued commands");
        if (loaded.size() == static_cast<size_t>(kCount)) {
            expect(loaded.front() == "set k0 v0", "First queued AOF record should match");
            expect(loaded.back() == "set k249 v249", "Last queued AOF record should match");
        }
    }

    // Truncated & blank records alongside valid records
    {
        std::ofstream out(aofPath, std::ios::app);
        out << "\n";
        out << "set trunc_no_val\n";
        out << "setex trunc_no_ttl\n";
        out << "set partial_ok recovered_val"; // truncated trailing line without newline
    }

    {
        StorageEngine recovered(aofPath);
        expect(recovered.get("k0") == "v0", "Valid record k0 should recover");
        expect(recovered.get("k249") == "v249", "Valid record k249 should recover");
        expect(recovered.get("trunc_no_val") == "Data not found", "Truncated set record must be ignored");
        expect(recovered.get("trunc_no_ttl") == "Data not found", "Truncated setex record must be ignored");
        expect(recovered.get("partial_ok") == "recovered_val", "Valid trailing line without newline still loads");
    }

    std::remove(aofPath.c_str());
}

// =========================================================
// Task E: RESPParser Additional Tests
// =========================================================

void testRESPParserAdditionalEdgeCases() {
    // 1. Embedded null bytes (\0)
    const std::string binPayload("a\0b\0c", 5);
    const std::string binFrame = "*3\r\n$3\r\nSET\r\n$3\r\nbin\r\n$5\r\n" + binPayload + "\r\n";
    auto binRes = RESPParser::parseFrame(binFrame);
    expect(binRes.status == RESPParser::ParseStatus::Ok, "RESP frame with embedded NUL bytes must parse");
    expect(binRes.consumedBytes == binFrame.size(), "Binary RESP frame consumedBytes must match");
    if (binRes.tokens.size() == 3) {
        expect(binRes.tokens[2].size() == 5 && binRes.tokens[2] == binPayload,
               "Binary bulk token must preserve embedded NUL bytes");
    }

    // 2. Large payload (64 KiB) in one piece and incremental chunks
    const std::string largePayload(65536, 'Z');
    const std::string largeFrame = "*3\r\n$3\r\nSET\r\n$3\r\nbig\r\n$65536\r\n" + largePayload + "\r\n";
    auto largeRes = RESPParser::parseFrame(largeFrame);
    expect(largeRes.status == RESPParser::ParseStatus::Ok, "64 KiB RESP payload must parse");
    if (largeRes.tokens.size() == 3) {
        expect(largeRes.tokens[2] == largePayload, "64 KiB RESP payload must match byte-for-byte");
    }

    std::string chunked;
    bool completedEarly = false;
    for (size_t pos = 0; pos < largeFrame.size(); pos += 512) {
        chunked.append(largeFrame, pos, (std::min)(static_cast<size_t>(512), largeFrame.size() - pos));
        auto r = RESPParser::parseFrame(chunked);
        if (pos + 512 < largeFrame.size()) {
            if (r.status != RESPParser::ParseStatus::Incomplete) {
                completedEarly = true;
            }
        } else {
            expect(r.status == RESPParser::ParseStatus::Ok && r.consumedBytes == largeFrame.size(),
                   "Final chunk of 64 KiB frame must complete cleanly");
        }
    }
    expect(!completedEarly, "Incomplete 64 KiB chunks must remain Incomplete");

    // 3. Bulk length & header boundary conditions
    const std::string oversizedBulkLen = "*1\r\n$67108865\r\n"; // > 64 MiB limit
    expect(RESPParser::parseFrame(oversizedBulkLen).status == RESPParser::ParseStatus::Error,
           "Bulk length > 64 MiB must return Error");

    const std::string oversizedArrayCount = "*1048577\r\n"; // > 1M limit
    expect(RESPParser::parseFrame(oversizedArrayCount).status == RESPParser::ParseStatus::Error,
           "Array count > 1M must return Error");

    const std::string longHeader(70, '1');
    expect(RESPParser::parseFrame("*" + longHeader).status == RESPParser::ParseStatus::Error,
           "Header line > 64 bytes without newline must return Error");
    expect(RESPParser::parseFrame("*1\r\n$" + longHeader).status == RESPParser::ParseStatus::Error,
           "Bulk header line > 64 bytes without newline must return Error");

    // 4. Multiple pipelined frames (4 consecutive commands)
    const std::string cmd1 = "*3\r\n$3\r\nSET\r\n$1\r\na\r\n$1\r\n1\r\n";
    const std::string cmd2 = "*2\r\n$3\r\nGET\r\n$1\r\na\r\n";
    const std::string cmd3 = "*4\r\n$5\r\nSETEX\r\n$1\r\nb\r\n$2\r\n10\r\n$1\r\n2\r\n";
    const std::string cmd4 = "*1\r\n$4\r\nQUIT\r\n";
    std::string pipeline = cmd1 + cmd2 + cmd3 + cmd4;

    std::vector<std::string> ops;
    while (!pipeline.empty()) {
        auto r = RESPParser::parseFrame(pipeline);
        expect(r.status == RESPParser::ParseStatus::Ok, "Pipelined frame should parse Ok");
        if (r.status != RESPParser::ParseStatus::Ok) {
            break;
        }
        ops.push_back(r.tokens[0]);
        pipeline.erase(0, r.consumedBytes);
    }
    expect(pipeline.empty(), "Pipeline buffer should be fully consumed");
    expect(ops == std::vector<std::string>({"SET", "GET", "SETEX", "QUIT"}),
           "All 4 pipelined commands should parse in exact order");

    // 5. Incomplete headers and payloads
    const std::vector<std::string> incompletes = {
        "",
        "*",
        "*2",
        "*2\r",
        "*2\r\n",
        "*2\r\n$",
        "*2\r\n$3",
        "*2\r\n$3\r",
        "*2\r\n$3\r\nSET",
        "*1\r\n$5\r\nabcde",
        "*1\r\n$5\r\nabcde\r"
    };
    for (const auto& inc : incompletes) {
        expect(RESPParser::parseFrame(inc).status == RESPParser::ParseStatus::Incomplete,
               "Input must be Incomplete");
    }
}

} // namespace

int main() {
    testStorageEngineBasicAndOverwriteAndDel();
    testStorageEngineLazyAndCleanerTTLExpiration();
    testStorageEngineVersionedHeapInvalidation();
    testStorageEngineConcurrentAccess();
    testStorageEngineRecoverHugeTimestampOverflow();
    testCommandParser();
    testRESPSerializer();
    testPersistenceLifecycleAndRecovery();
    testRESPParserAdditionalEdgeCases();

    if (g_failures != 0) {
        std::cerr << g_failures << " unit test(s) failed.\n";
        return 1;
    }

    std::cout << "All Task 2.1 unit tests passed.\n";
    return 0;
}
