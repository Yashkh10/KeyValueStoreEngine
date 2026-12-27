cmake_minimum_required(VERSION 3.10)

project(KeyValueStoreEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(KeyValueStoreEngine
    src/main.cpp

    # Server
    src/server/Server.cpp

    # Parser
    src/parser/CommandParser.cpp
    src/parser/RESPParser.cpp

    # Storage
    src/storage/StorageEngine.cpp
    src/storage/Persistence.cpp

    # Protocol
    src/protocol/RESPSerializer.cpp

    # Commands (KV)
    src/commands/SetCommand.cpp
    src/commands/SetWithTTLCommand.cpp
    src/commands/GetCommand.cpp
    src/commands/DelCommand.cpp
    src/commands/TTLCommand.cpp
    src/commands/QuitCommand.cpp
    src/commands/InvalidCommand.cpp

    # Factory
    src/commands/CommandFactory.cpp

    # =========================
    # PUBSUB (ADD THIS)
    # =========================
    src/commands/pubsub/SubscribeCommand.cpp
    src/commands/pubsub/PublishCommand.cpp
    src/commands/pubsub/UnsubscribeCommand.cpp

    # PubSub core system
    src/pubsub/PubSubManager.cpp
)

# Windows socket library
if (WIN32)
    target_link_libraries(KeyValueStoreEngine PRIVATE ws2_32)
endif()

enable_testing()

add_executable(phase1_tests
    tests/phase1_tests.cpp

    src/parser/CommandParser.cpp
    src/parser/RESPParser.cpp
    src/protocol/RESPSerializer.cpp
    src/storage/StorageEngine.cpp
    src/storage/Persistence.cpp
    src/pubsub/PubSubManager.cpp

    src/commands/SetCommand.cpp
    src/commands/SetWithTTLCommand.cpp
    src/commands/GetCommand.cpp
    src/commands/DelCommand.cpp
    src/commands/TTLCommand.cpp
    src/commands/QuitCommand.cpp
    src/commands/InvalidCommand.cpp
    src/commands/CommandFactory.cpp
    src/commands/pubsub/SubscribeCommand.cpp
    src/commands/pubsub/PublishCommand.cpp
    src/commands/pubsub/UnsubscribeCommand.cpp
)

if (WIN32)
    target_link_libraries(phase1_tests PRIVATE ws2_32)
endif()

add_test(NAME phase1_tests COMMAND phase1_tests)

add_executable(unit_tests
    tests/unit_tests.cpp

    src/parser/CommandParser.cpp
    src/parser/RESPParser.cpp
    src/protocol/RESPSerializer.cpp
    src/storage/StorageEngine.cpp
    src/storage/Persistence.cpp
)

add_test(NAME unit_tests COMMAND unit_tests)

add_executable(concurrency_tests
    tests/concurrency_tests.cpp

    src/pubsub/PubSubManager.cpp
    src/storage/StorageEngine.cpp
    src/storage/Persistence.cpp
)

if (WIN32)
    target_link_libraries(concurrency_tests PRIVATE ws2_32)
endif()

add_test(NAME concurrency_tests COMMAND concurrency_tests)

add_executable(tcp_integration_tests
    tests/tcp_integration_tests.cpp
)

add_dependencies(tcp_integration_tests KeyValueStoreEngine)
target_compile_definitions(tcp_integration_tests PRIVATE
    KV_SERVER_EXE="$<TARGET_FILE:KeyValueStoreEngine>"
)

if (WIN32)
    target_link_libraries(tcp_integration_tests PRIVATE ws2_32)
endif()

add_test(NAME tcp_integration_tests COMMAND tcp_integration_tests)