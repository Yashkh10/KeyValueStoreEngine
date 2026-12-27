#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "../src/commands/CommandFactory.h"
#include "../src/parser/CommandParser.h"
#include "../src/parser/RESPParser.h"
#include "../src/pubsub/PubSubManager.h"
#include "../src/server/CommandContext.h"
#include "../src/storage/StorageEngine.h"
#include "../src/types/CommandData.h"

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
        ++g_failures;
    }
}

void testRESPParserValidAndEmbeddedNewlines() {
    const std::string frame = "*3\r\n$3\r\nSET\r\n$2\r\nk1\r\n$6\r\nhi\r\nlo\r\n";
    auto res = RESPParser::parseFrame(frame);
    expect(res.status == RESPParser::ParseStatus::Ok, "Valid RESP frame with CRLF in value should parse");
    expect(res.consumedBytes == frame.size(), "Consumed bytes should match frame length");
    expect(res.tokens.size() == 3, "Expected 3 tokens");
    if (res.tokens.size() == 3) {
        expect(res.tokens[0] == "SET", "Token 0 should be SET");
        expect(res.tokens[1] == "k1", "Token 1 should be k1");
        expect(res.tokens[2] == "hi\r\nlo", "Token 2 should preserve embedded CRLF");
    }

    const std::string emptyBulk = "*2\r\n$3\r\nSET\r\n$0\r\n\r\n";
    auto emptyRes = RESPParser::parseFrame(emptyBulk);
    expect(emptyRes.status == RESPParser::ParseStatus::Ok, "Empty bulk string should parse");
    if (emptyRes.tokens.size() == 2) {
        expect(emptyRes.tokens[1].empty(), "Empty bulk token should be empty string");
    }
}

void testRESPParserPartialAndPipelined() {
    const std::string first = "*3\r\n$3\r\nSET\r\n$2\r\np1\r\n$2\r\nv1\r\n";
    const std::string second = "*2\r\n$3\r\nGET\r\n$2\r\np1\r\n";

    // Partial checks at every prefix length
    for (size_t len = 0; len < first.size(); ++len) {
        auto partial = RESPParser::parseFrame(first.substr(0, len));
        expect(partial.status == RESPParser::ParseStatus::Incomplete,
               "Prefix length " + std::to_string(len) + " must be Incomplete");
        expect(!RESPParser::hasCompleteMessage(first.substr(0, len)),
               "hasCompleteMessage must be false for partial frame");
    }

    // Pipelined buffer
    std::string pipelined = first + second;
    auto r1 = RESPParser::parseFrame(pipelined);
    expect(r1.status == RESPParser::ParseStatus::Ok, "First pipelined frame should parse");
    expect(r1.consumedBytes == first.size(), "First frame should consume only first frame bytes");
    pipelined.erase(0, r1.consumedBytes);

    auto r2 = RESPParser::parseFrame(pipelined);
    expect(r2.status == RESPParser::ParseStatus::Ok, "Second pipelined frame should parse");
    expect(r2.consumedBytes == second.size(), "Second frame should consume exact second frame bytes");
    expect(r2.tokens.size() == 2 && r2.tokens[0] == "GET" && r2.tokens[1] == "p1",
           "Second frame tokens should be GET p1");
}

void testRESPParserEmptyAndInvalid() {
    std::string emptyAndNext = "*0\r\n*2\r\n$3\r\nGET\r\n$1\r\na\r\n";
    auto emptyRes = RESPParser::parseFrame(emptyAndNext);
    expect(emptyRes.status == RESPParser::ParseStatus::Empty, "*0\\r\\n should return Empty");
    expect(emptyRes.consumedBytes == 4, "*0\\r\\n should consume 4 bytes");
    emptyAndNext.erase(0, emptyRes.consumedBytes);
    auto nextRes = RESPParser::parseFrame(emptyAndNext);
    expect(nextRes.status == RESPParser::ParseStatus::Ok, "Frame after *0\\r\\n must still parse");

    const std::vector<std::string> invalidFrames = {
        "*abc\r\n",
        "*-1\r\n",
        "*-5\r\n",
        "*\r\n",
        "*2\n$1\na\n$1\nb\n",
        "*1\r\nnotbulk\r\n",
        "*1\r\n$abc\r\n",
        "*1\r\n$-1\r\n",
        "*1\r\n$3\r\nabcXX",
        "*1\r\n$9999999999999\r\n",
        "*9999999999999\r\n"
    };

    for (const auto& bad : invalidFrames) {
        auto res = RESPParser::parseFrame(bad);
        expect(res.status == RESPParser::ParseStatus::Error, "Invalid RESP should return Error: " + bad);
        expect(RESPParser::parse(bad).empty(), "RESPParser::parse should safely return empty on invalid input");
    }
}

void testCommandFactoryValidationAndSetexOrder() {
    const std::string aofPath = "phase1_test_factory.aof";
    std::remove(aofPath.c_str());

    {
        StorageEngine storage(aofPath);
        PubSubManager pubsub;
        CommandContext ctx{storage, pubsub, INVALID_SOCKET};

        const std::vector<CommandData> invalidCommands = {
            {"set", {}},
            {"set", {"k"}},
            {"set", {"k", "v", "extra"}},
            {"setex", {}},
            {"setex", {"k"}},
            {"setex", {"k", "10"}},
            {"setex", {"k", "10", "v", "extra"}},
            {"setex", {"k", "abc", "v"}},
            {"setex", {"k", "10abc", "v"}},
            {"setex", {"k", "0", "v"}},
            {"setex", {"k", "-5", "v"}},
            {"setex", {"k", "999999999999999", "v"}},
            {"get", {}},
            {"get", {"k", "extra"}},
            {"del", {}},
            {"del", {"k", "extra"}},
            {"ttl", {}},
            {"ttl", {"k", "extra"}},
            {"subscribe", {}},
            {"subscribe", {"c1", "c2"}},
            {"unsubscribe", {}},
            {"unsubscribe", {"c1", "c2"}},
            {"publish", {}},
            {"publish", {"c1"}},
            {"publish", {"c1", "m1", "extra"}}
        };

        for (const auto& data : invalidCommands) {
            auto cmd = CommandFactory::createCommand(data);
            expect(cmd != nullptr, "Factory must return non-null command");
            expect(cmd->execute(ctx) == "Invalid command",
                   "Expected Invalid command for op=" + data.operation + " argc=" + std::to_string(data.args.size()));
        }

        // Standard Redis order: SETEX key seconds value
        auto setexCmd = CommandFactory::createCommand({"setex", {"ttl_key", "5", "ttl_val"}});
        expect(setexCmd->execute(ctx) == "OK", "SETEX key seconds value should succeed");

        auto getCmd = CommandFactory::createCommand({"get", {"ttl_key"}});
        expect(getCmd->execute(ctx) == "ttl_val", "GET after SETEX should return value");

        int ttlRemaining = storage.ttl("ttl_key");
        expect(ttlRemaining >= 1 && ttlRemaining <= 5, "TTL should be between 1 and 5 seconds");
    }

    std::remove(aofPath.c_str());
}

void testAofRecoveryValidation() {
    const std::string aofPath = "phase1_test_recover.aof";
    std::remove(aofPath.c_str());

    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const long long futureMs = nowMs + 60000;
    const long long pastMs = nowMs - 60000;

    {
        std::ofstream out(aofPath);
        out << "set\n";
        out << "set truncated_key\n";
        out << "set valid_key valid value\n";
        out << "set to_delete temp\n";
        out << "del\n";
        out << "del to_delete\n";
        out << "setex\n";
        out << "setex bad_ttl notanumber v\n";
        out << "setex bad_ttl2 123abc v\n";
        out << "setex missing_val " << futureMs << "\n";
        out << "setex expired_key " << pastMs << " old_val\n";
        out << "setex future_key " << futureMs << " future val\n";
    }

    {
        StorageEngine storage(aofPath);
        expect(storage.get("valid_key") == "valid value", "Valid AOF set should recover");
        expect(storage.get("to_delete") == "Data not found", "Valid AOF del should remove key");
        expect(storage.get("truncated_key") == "Data not found", "Truncated AOF set must be ignored");
        expect(storage.get("bad_ttl") == "Data not found", "Non-numeric setex TTL must be ignored");
        expect(storage.get("bad_ttl2") == "Data not found", "Trailing-char setex TTL must be ignored");
        expect(storage.get("missing_val") == "Data not found", "Truncated setex without value must be ignored");
        expect(storage.get("expired_key") == "Data not found", "Expired setex must be skipped on recovery");
        expect(storage.get("future_key") == "future val", "Future setex must recover");
        expect(storage.ttl("future_key") > 0, "Recovered future setex must retain positive TTL");
    }

    std::remove(aofPath.c_str());
}

} // namespace

int main() {
    testRESPParserValidAndEmbeddedNewlines();
    testRESPParserPartialAndPipelined();
    testRESPParserEmptyAndInvalid();
    testCommandFactoryValidationAndSetexOrder();
    testAofRecoveryValidation();

    if (g_failures != 0) {
        std::cerr << g_failures << " test(s) failed.\n";
        return 1;
    }

    std::cout << "All Phase 1 regression tests passed.\n";
    return 0;
}
