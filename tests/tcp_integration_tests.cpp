#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#ifndef KV_SERVER_EXE
#error "KV_SERVER_EXE must be defined by CMake"
#endif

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

int pickEphemeralPort() {
    SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (probe == INVALID_SOCKET) {
        return 0;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(0);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        closesocket(probe);
        return 0;
    }

    int len = sizeof(addr);
    if (getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) == SOCKET_ERROR) {
        closesocket(probe);
        return 0;
    }

    int port = ntohs(addr.sin_port);
    closesocket(probe);
    return port;
}

struct ServerProcessGuard {
    PROCESS_INFORMATION pi{};
    bool started = false;
    std::string workDir;

    bool start(int port) {
        char tempPath[MAX_PATH]{};
        if (GetTempPathA(MAX_PATH, tempPath) == 0) {
            return false;
        }
        workDir = std::string(tempPath) + "kv_tcp_test_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(port);
        CreateDirectoryA(workDir.c_str(), nullptr);

        std::string cmdLine = "\"" + std::string(KV_SERVER_EXE) + "\" " + std::to_string(port);
        std::vector<char> mutableCmd(cmdLine.begin(), cmdLine.end());
        mutableCmd.push_back('\0');

        STARTUPINFOA si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;

        if (!CreateProcessA(
                nullptr,
                mutableCmd.data(),
                nullptr,
                nullptr,
                FALSE,
                CREATE_NO_WINDOW,
                nullptr,
                workDir.c_str(),
                &si,
                &pi)) {
            return false;
        }

        started = true;
        return true;
    }

    void stop() {
        if (started) {
            TerminateProcess(pi.hProcess, 0);
            WaitForSingleObject(pi.hProcess, 2000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            started = false;
        }
        if (!workDir.empty()) {
            std::string aof = workDir + "\\data.aof";
            DeleteFileA(aof.c_str());
            RemoveDirectoryA(workDir.c_str());
            workDir.clear();
        }
    }

    ~ServerProcessGuard() {
        stop();
    }
};

struct TcpClient {
    SOCKET sock = INVALID_SOCKET;

    bool connectTo(int port, int timeoutMs = 2000) {
        sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (sock == INVALID_SOCKET) {
            return false;
        }

        DWORD tv = static_cast<DWORD>(timeoutMs);
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u_short>(port));
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

        if (connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            closesocket(sock);
            sock = INVALID_SOCKET;
            return false;
        }
        return true;
    }

    bool sendAll(const std::string& data) {
        size_t totalSent = 0;
        while (totalSent < data.size()) {
            int n = send(sock, data.data() + totalSent, static_cast<int>(data.size() - totalSent), 0);
            if (n <= 0) {
                return false;
            }
            totalSent += static_cast<size_t>(n);
        }
        return true;
    }

    std::string recvExactOrWait(size_t expectedBytes, int timeoutMs = 1500) {
        std::string out;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (out.size() < expectedBytes) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                break;
            }
            int remainingMs = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            fd_set readfds;
            FD_ZERO(&readfds);
            FD_SET(sock, &readfds);
            timeval tv{};
            tv.tv_sec = remainingMs / 1000;
            tv.tv_usec = (remainingMs % 1000) * 1000;
            int act = select(0, &readfds, nullptr, nullptr, &tv);
            if (act <= 0) {
                break;
            }
            char buf[4096];
            int n = recv(sock, buf, sizeof(buf), 0);
            if (n <= 0) {
                break;
            }
            out.append(buf, static_cast<size_t>(n));
        }
        return out;
    }

    void close() {
        if (sock != INVALID_SOCKET) {
            closesocket(sock);
            sock = INVALID_SOCKET;
        }
    }

    ~TcpClient() {
        close();
    }
};

bool waitForServer(int port, TcpClient& client, int maxWaitMs = 3000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxWaitMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (client.connectTo(port, 1000)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    return false;
}

std::string respBulk(const std::string& s) {
    return "$" + std::to_string(s.size()) + "\r\n" + s + "\r\n";
}

std::string respCmd(const std::vector<std::string>& args) {
    std::string out = "*" + std::to_string(args.size()) + "\r\n";
    for (const auto& a : args) {
        out += respBulk(a);
    }
    return out;
}

} // namespace

int main() {
    WSAInitGuard wsa;
    if (!wsa.ok) {
        std::cerr << "[FAIL] WSAStartup failed\n";
        return 1;
    }

    const int port = pickEphemeralPort();
    expect(port > 0, "Should allocate an ephemeral loopback port");
    if (port <= 0) {
        return 1;
    }

    ServerProcessGuard server;
    expect(server.start(port), "Isolated KeyValueStoreEngine process should start");
    if (!server.started) {
        return 1;
    }

    TcpClient c1, c2, c3, subClient;
    expect(waitForServer(port, c1), "Client 1 should connect to test server");
    expect(c2.connectTo(port), "Client 2 should connect simultaneously");
    expect(c3.connectTo(port), "Client 3 should connect simultaneously");
    expect(subClient.connectTo(port), "SubClient should connect simultaneously");

    if (g_failures != 0) {
        return 1;
    }

    // 1 & 2. Multiple simultaneous clients: SET from c1, GET from c2, SETEX from c3, GET from c1
    expect(c1.sendAll(respCmd({"SET", "shared_k", "shared_v"})), "c1 sends SET");
    expect(c1.recvExactOrWait(5) == "+OK\r\n", "c1 receives +OK");

    expect(c2.sendAll(respCmd({"GET", "shared_k"})), "c2 sends GET");
    expect(c2.recvExactOrWait(respBulk("shared_v").size()) == respBulk("shared_v"),
           "c2 gets shared_v written by c1");

    expect(c3.sendAll(respCmd({"SETEX", "ttl_k", "10", "ttl_v"})), "c3 sends SETEX");
    expect(c3.recvExactOrWait(5) == "+OK\r\n", "c3 receives +OK for SETEX");

    expect(c1.sendAll(respCmd({"GET", "ttl_k"})), "c1 sends GET ttl_k");
    expect(c1.recvExactOrWait(respBulk("ttl_v").size()) == respBulk("ttl_v"),
           "c1 gets ttl_v written by c3");

    // 3. Partial RESP request delivery across two TCP sends
    const std::string partialCmd = respCmd({"SET", "part_k", "hello"});
    const size_t splitAt = partialCmd.size() - 4;
    expect(c1.sendAll(partialCmd.substr(0, splitAt)), "c1 sends partial RESP prefix");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    expect(c1.sendAll(partialCmd.substr(splitAt)), "c1 sends remaining RESP suffix");
    expect(c1.recvExactOrWait(5) == "+OK\r\n", "Partial RESP SET should return +OK");

    expect(c2.sendAll(respCmd({"GET", "part_k"})), "c2 gets part_k");
    expect(c2.recvExactOrWait(respBulk("hello").size()) == respBulk("hello"),
           "part_k should equal hello after partial delivery");

    // 4. Multiple pipelined commands in a single send()
    const std::string pipelined =
        respCmd({"SET", "p1", "v1"}) +
        respCmd({"SET", "p2", "v2"}) +
        respCmd({"GET", "p1"}) +
        respCmd({"GET", "p2"});
    const std::string expectedPipelineResp = "+OK\r\n+OK\r\n" + respBulk("v1") + respBulk("v2");
    expect(c1.sendAll(pipelined), "c1 sends 4 pipelined commands");
    expect(c1.recvExactOrWait(expectedPipelineResp.size()) == expectedPipelineResp,
           "All 4 pipelined commands should return exact responses in order");

    // 5. Pub/Sub message delivery between clients
    expect(subClient.sendAll(respCmd({"SUBSCRIBE", "events"})), "subClient subscribes to events");
    expect(subClient.recvExactOrWait(5) == "+OK\r\n", "subClient receives +OK");

    expect(c1.sendAll(respCmd({"PUBLISH", "events", "event_payload"})), "c1 publishes to events");
    expect(c1.recvExactOrWait(5) == "+OK\r\n", "Publisher c1 receives +OK");
    expect(subClient.recvExactOrWait(std::string("event_payload\r\n").size()) == "event_payload\r\n",
           "subClient receives published message");

    // 6. Client disconnection (abrupt mid-frame + subscribed disconnect + QUIT) and subsequent server operation
    expect(c3.sendAll("*3\r\n$3\r\nSET\r\n$4\r\nabrt"), "c3 sends incomplete request before abrupt close");
    c3.close();
    subClient.close();
    std::this_thread::sleep_for(std::chrono::milliseconds(40));

    expect(c1.sendAll(respCmd({"PUBLISH", "events", "after_sub_close"})), "Publish after subscriber close");
    expect(c1.recvExactOrWait(5) == "+OK\r\n", "Server stays responsive on PUBLISH after subscriber disconnect");

    expect(c1.sendAll(respCmd({"QUIT"})), "c1 sends QUIT");
    expect(c1.recvExactOrWait(6) == "+Bye\r\n", "c1 receives +Bye on QUIT");
    c1.close();

    // 7. Malformed request followed by valid request on remaining client c2
    const std::string errResp = respBulk("Invalid command");
    expect(c2.sendAll("*abc\r\n"), "c2 sends malformed RESP header");
    expect(c2.recvExactOrWait(errResp.size()) == errResp, "c2 receives Invalid command for *abc");

    expect(c2.sendAll(respCmd({"GET"})), "c2 sends missing-arg GET");
    expect(c2.recvExactOrWait(errResp.size()) == errResp, "c2 receives Invalid command for missing-arg GET");

    expect(c2.sendAll(respCmd({"GET", "shared_k"})), "c2 sends valid GET after malformed requests");
    expect(c2.recvExactOrWait(respBulk("shared_v").size()) == respBulk("shared_v"),
           "Server recovers and executes valid GET after malformed requests");

    c2.close();
    server.stop();

    if (g_failures != 0) {
        std::cerr << g_failures << " TCP integration assertion(s) failed.\n";
        return 1;
    }

    std::cout << "All Task 2.3 TCP integration tests passed.\n";
    return 0;
}
