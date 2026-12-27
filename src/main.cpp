#include <cctype>
#include <iostream>
#include <string>
#include "server/Server.h"

int main(int argc, char* argv[]) {
    int port = 6379;
    if (argc >= 2) {
        std::string raw(argv[1]);
        long long parsed = 0;
        bool valid = !raw.empty();
        for (unsigned char ch : raw) {
            if (!std::isdigit(ch)) {
                valid = false;
                break;
            }
            parsed = parsed * 10 + (ch - '0');
            if (parsed > 65535) {
                valid = false;
                break;
            }
        }
        if (!valid || parsed <= 0) {
            std::cout << "Invalid port\n";
            return 1;
        }
        port = static_cast<int>(parsed);
    }

    Server redisServer(port);
    if(!redisServer.start()){
        std::cout<<"Failed to start server\n";
        return 1;
    }

    redisServer.run();
    redisServer.cleanup();
    return 0;
}