#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "../src/pubsub/PubSubManager.h"
#include "../src/storage/StorageEngine.h"

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
        ++g_failures;
    }
}

struct WSAInitGuard {
    bool ok = false;
    WSAInitGuard() {
        WSADATA wsaData{};
        ok = (WSAStartup(MAKEWORD(2, 2), &wsaData) == 0);
    }
    ~WSAInitGuard() {
        if (ok) {
            WSACleanup();
        }
    }
};

struct LoopbackPair {
    SOCKET sendSock = INVALID_SOCKET;
    SOCKET recvSock = INVALID_SOCKET;

    bool create(int recvTimeoutMs = 500) {
        SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == INVALID_SOCKET) {
            return false;
        }

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(0); // Ephemeral OS-assigned port (never touches 6379)
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

        if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            closesocket(listener);
            return false;
        }

        int addrLen = sizeof(addr);
        if (getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &addrLen) == SOCKET_ERROR) {
            closesocket(listener);
            return false;
        }

        if (listen(listener, 1) == SOCKET_ERROR) {
            closesocket(listener);
            return false;
        }

        recvSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (recvSock == INVALID_SOCKET) {
            closesocket(listener);
            return false;
        }

        DWORD timeout = static_cast<DWORD>(recvTimeoutMs);
        setsockopt(recvSock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

        if (connect(recvSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            closesocket(recvSock);
            recvSock = INVALID_SOCKET;
            closesocket(listener);
            return false;
        }

        sendSock = accept(listener, nullptr, nullptr);
        closesocket(listener);
        if (sendSock == INVALID_SOCKET) {
            closesocket(recvSock);
            recvSock = INVALID_SOCKET;
            return false;
        }

        return true;
    }

    void closeSend() {
        if (sendSock != INVALID_SOCKET) {
            closesocket(sendSock);
            sendSock = INVALID_SOCKET;
        }
    }

    void closeAll() {
        closeSend();
        if (recvSock != INVALID_SOCKET) {
            closesocket(recvSock);
            recvSock = INVALID_SOCKET;
        }
    }

    ~LoopbackPair() {
        closeAll();
    }
};

std::string recvAvailable(SOCKET sock, int waitMs = 150) {
    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(sock, &readfds);

    timeval tv{};
    tv.tv_sec = waitMs / 1000;
    tv.tv_usec = (waitMs % 1000) * 1000;

    std::string out;
    while (select(0, &readfds, nullptr, nullptr, &tv) > 0) {
        char buf[4096];
        int n = recv(sock, buf, sizeof(buf), 0);
        if (n <= 0) {
            break;
        }
        out.append(buf, static_cast<size_t>(n));
        FD_ZERO(&readfds);
        FD_SET(sock, &readfds);
        tv.tv_sec = 0;
        tv.tv_usec = 20000; // drain any queued follow-up chunk
    }
    return out;
}

// =========================================================
// Section 2: Pub/Sub Unit Tests
// =========================================================

void testPubSubSingleAndMultiSubscriber() {
    LoopbackPair p1, p2, p3;
    expect(p1.create() && p2.create() && p3.create(), "Loopback pairs should be created");

    PubSubManager pubsub;

    // Publish with no subscribers
    pubsub.publish("empty_ch", "nobody");

    // Subscribe one client to one channel
    pubsub.subscribe("ch1", p1.sendSock);
    pubsub.publish("ch1", "hello1");
    expect(recvAvailable(p1.recvSock) == "hello1\r\n", "Single subscriber should receive hello1\\r\\n");
    expect(recvAvailable(p2.recvSock, 30).empty(), "Unsubscribed client p2 must receive nothing");

    // Subscribe multiple clients to one channel
    pubsub.subscribe("ch1", p2.sendSock);
    pubsub.subscribe("ch1", p3.sendSock);
    pubsub.publish("ch1", "broadcast");

    expect(recvAvailable(p1.recvSock) == "broadcast\r\n", "Multi-subscriber p1 should receive broadcast");
    expect(recvAvailable(p2.recvSock) == "broadcast\r\n", "Multi-subscriber p2 should receive broadcast");
    expect(recvAvailable(p3.recvSock) == "broadcast\r\n", "Multi-subscriber p3 should receive broadcast");

    // Subscribe one client to multiple channels
    pubsub.subscribe("ch2", p1.sendSock);
    pubsub.publish("ch2", "msg_ch2");
    expect(recvAvailable(p1.recvSock) == "msg_ch2\r\n", "Client subscribed to multiple channels receives ch2");
    expect(recvAvailable(p2.recvSock, 30).empty(), "p2 not subscribed to ch2 must receive nothing");
}

void testPubSubUnsubscribeAndDisconnectCleanup() {
    LoopbackPair p1, p2;
    expect(p1.create() && p2.create(), "Loopback pairs should be created");

    PubSubManager pubsub;
    pubsub.subscribe("a", p1.sendSock);
    pubsub.subscribe("b", p1.sendSock);
    pubsub.subscribe("b", p2.sendSock);

    // Unsubscribe from one channel
    pubsub.unsubscribe("a", p1.sendSock);
    pubsub.publish("a", "after_unsub_a");
    pubsub.publish("b", "still_on_b");

    expect(recvAvailable(p1.recvSock) == "still_on_b\r\n", "p1 should only receive ch b after unsubscribing a");
    expect(recvAvailable(p2.recvSock) == "still_on_b\r\n", "p2 should receive ch b");

    // Unsubscribe from all channels
    pubsub.unsubscribeAll(p1.sendSock);
    pubsub.publish("b", "after_unsub_all");
    expect(recvAvailable(p1.recvSock, 30).empty(), "p1 should receive nothing after unsubscribeAll");
    expect(recvAvailable(p2.recvSock) == "after_unsub_all\r\n", "p2 should still receive after p1 unsubscribeAll");

    // Disconnect cleanup simulation
    pubsub.subscribe("b", p1.sendSock);
    SOCKET closedSock = p1.sendSock;
    p1.closeSend();
    pubsub.unsubscribeAll(closedSock);
    pubsub.publish("b", "after_disconnect");
    expect(recvAvailable(p2.recvSock) == "after_disconnect\r\n", "p2 should receive cleanly after p1 disconnect");

    // Unsubscribing non-subscribed channel / client is a safe no-op
    pubsub.unsubscribe("nonexistent", p2.sendSock);
    pubsub.unsubscribeAll(INVALID_SOCKET);
    pubsub.unsubscribeAll(p2.sendSock);
    pubsub.publish("b", "nobody_left");
    expect(recvAvailable(p2.recvSock, 30).empty(), "No messages after final subscriber unsubscribes");
}

void testPubSubRepeatedAndEmptyEdgeCases() {
    LoopbackPair p1;
    expect(p1.create(), "Loopback pair should be created");

    PubSubManager pubsub;

    // Duplicate subscribe should deliver only once per publish (set semantics)
    for (int i = 0; i < 25; ++i) {
        pubsub.subscribe("dup_ch", p1.sendSock);
    }
    pubsub.publish("dup_ch", "once");
    expect(recvAvailable(p1.recvSock) == "once\r\n", "Duplicate subscribes must not duplicate delivered messages");

    // Repeated subscribe / unsubscribe cycles
    for (int i = 0; i < 50; ++i) {
        pubsub.subscribe("cycle_ch", p1.sendSock);
        pubsub.unsubscribe("cycle_ch", p1.sendSock);
    }
    pubsub.publish("cycle_ch", "gone");
    expect(recvAvailable(p1.recvSock, 30).empty(), "Repeated subscribe/unsubscribe should leave channel empty");

    // Empty channel and empty message edge cases
    pubsub.subscribe("", p1.sendSock);
    pubsub.publish("", "");
    expect(recvAvailable(p1.recvSock) == "\r\n", "Empty channel + empty message should deliver CRLF");
    pubsub.unsubscribe("", p1.sendSock);
    pubsub.publish("", "after_empty");
    expect(recvAvailable(p1.recvSock, 30).empty(), "Unsubscribing empty channel should succeed");
}

// =========================================================
// Section 3: Concurrency Stress Tests
// =========================================================

void testConcurrentPubSubStress() {
    constexpr int kTotalSubs = 6;
    std::vector<LoopbackPair> subs(kTotalSubs);
    for (int i = 0; i < kTotalSubs; ++i) {
        expect(subs[i].create(200), "Stress loopback pair created");
    }

    PubSubManager pubsub;
    // Pre-subscribe subs[0] on ch_0 so concurrent publishers are guaranteed at least one active subscriber
    pubsub.subscribe("ch_0", subs[0].sendSock);
    std::atomic<bool> stopReaders{false};
    std::atomic<size_t> totalBytesReceived{0};

    // Drain recv sockets concurrently so TCP buffers never stall send()
    std::vector<std::thread> readers;
    for (int i = 0; i < kTotalSubs; ++i) {
        SOCKET rSock = subs[i].recvSock;
        readers.emplace_back([rSock, &stopReaders, &totalBytesReceived]() {
            char buf[4096];
            while (!stopReaders.load()) {
                fd_set readfds;
                FD_ZERO(&readfds);
                FD_SET(rSock, &readfds);
                timeval tv{0, 20000};
                int act = select(0, &readfds, nullptr, nullptr, &tv);
                if (act > 0) {
                    int n = recv(rSock, buf, sizeof(buf), 0);
                    if (n > 0) {
                        totalBytesReceived.fetch_add(static_cast<size_t>(n));
                    } else if (n == 0) {
                        break;
                    }
                }
            }
        });
    }

    // 3 publisher threads
    constexpr int kPublishers = 3;
    static constexpr int kMsgsPerPublisher = 120;
    std::vector<std::thread> publishers;
    for (int p = 0; p < kPublishers; ++p) {
        publishers.emplace_back([&pubsub, p]() {
            for (int m = 0; m < kMsgsPerPublisher; ++m) {
                pubsub.publish("ch_" + std::to_string(m % 5), "p" + std::to_string(p) + "_" + std::to_string(m));
                pubsub.publish("dyn_" + std::to_string(m % 40), "dyn_msg");
            }
        });
    }

    // 2 subscriber churn threads on subs[1..3] (leaving subs[0] stably subscribed to ch_0 during stress)
    std::vector<std::thread> subWorkers;
    for (int s = 0; s < 2; ++s) {
        subWorkers.emplace_back([&pubsub, &subs, s]() {
            for (int iter = 0; iter < 150; ++iter) {
                SOCKET sock = subs[1 + ((s * 2 + iter) % 3)].sendSock;
                const std::string ch = "ch_" + std::to_string(iter % 5);
                const std::string dyn = "dyn_" + std::to_string(iter % 40);
                pubsub.subscribe(ch, sock);
                pubsub.subscribe(dyn, sock);
                if (iter % 3 == 0) {
                    pubsub.unsubscribe(ch, sock);
                }
                if (iter % 10 == 0) {
                    pubsub.unsubscribeAll(sock);
                }
            }
        });
    }

    // 1 subscriber disconnect-during-publish thread on subs[4..5]
    std::thread disconnectWorker([&pubsub, &subs]() {
        for (int idx = 4; idx < 6; ++idx) {
            SOCKET s = subs[idx].sendSock;
            pubsub.subscribe("ch_0", s);
            pubsub.subscribe("ch_1", s);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            subs[idx].closeSend();
            pubsub.unsubscribeAll(s);
        }
    });

    for (auto& t : publishers) t.join();
    for (auto& t : subWorkers) t.join();
    disconnectWorker.join();

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    stopReaders.store(true);
    for (auto& t : readers) t.join();

    // Clean up remaining subscriptions and verify maps are clean
    for (int i = 0; i < 4; ++i) {
        pubsub.unsubscribeAll(subs[i].sendSock);
    }
    pubsub.publish("ch_0", "post_cleanup");
    expect(recvAvailable(subs[0].recvSock, 30).empty(), "Post-cleanup publish should have zero subscribers");
    expect(totalBytesReceived.load() > 0, "Subscribers should have received concurrent messages");
}

void testConcurrentStorageCleanerAndPersistenceStress() {
    const std::string aofPath = "concurrency_test_storage.aof";
    std::remove(aofPath.c_str());

    {
        StorageEngine storage(aofPath);

        constexpr int kWorkers = 4;
        static constexpr int kOpsPerWorker = 350;
        std::vector<std::thread> workers;
        for (int w = 0; w < kWorkers; ++w) {
            workers.emplace_back([&storage, w]() {
                for (int i = 0; i < kOpsPerWorker; ++i) {
                    const std::string key = "sk_" + std::to_string(i % 25);
                    switch ((i + w) % 5) {
                        case 0:
                            storage.set(key, "v_" + std::to_string(w) + "_" + std::to_string(i));
                            break;
                        case 1:
                            storage.setWithTTL(key, "tv_" + std::to_string(w), 1);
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

        for (auto& t : workers) {
            t.join();
        }

        // Write sentinel keys with and without TTL and let cleanerThread sweep expired TTLs
        storage.set("survive", "yes");
        storage.setWithTTL("expire_me", "soon", 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(1300));

        expect(storage.get("survive") == "yes", "Persistent key must survive concurrent stress and cleaner sweep");
        expect(storage.get("expire_me") == "Data not found", "TTL key must expire cleanly under cleanerThread");
    } // Verifies cleanerThread and Persistence::writerThread join cleanly and flush AOF

    // Verify recovered AOF reloads without error and preserves surviving key
    {
        StorageEngine reloaded(aofPath);
        expect(reloaded.get("survive") == "yes", "Surviving key must reload cleanly from stress AOF");
        expect(reloaded.get("expire_me") == "Data not found", "Expired key must not reload as active");
    }

    std::remove(aofPath.c_str());
}

} // namespace

int main() {
    WSAInitGuard wsa;
    if (!wsa.ok) {
        std::cerr << "[FAIL] WSAStartup failed\n";
        return 1;
    }

    testPubSubSingleAndMultiSubscriber();
    testPubSubUnsubscribeAndDisconnectCleanup();
    testPubSubRepeatedAndEmptyEdgeCases();
    testConcurrentPubSubStress();
    testConcurrentStorageCleanerAndPersistenceStress();

    if (g_failures != 0) {
        std::cerr << g_failures << " concurrency/PubSub test(s) failed.\n";
        return 1;
    }

    std::cout << "All Task 2.2 Pub/Sub and concurrency tests passed.\n";
    return 0;
}
