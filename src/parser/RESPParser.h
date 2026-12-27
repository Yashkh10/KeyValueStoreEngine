#pragma once

#include <cstddef>
#include <string>
#include <vector>

class RESPParser {
public:
    enum class ParseStatus {
        Ok,
        Incomplete,
        Empty,
        Error
    };

    struct ParseResult {
        ParseStatus status = ParseStatus::Error;
        std::vector<std::string> tokens;
        size_t consumedBytes = 0;
    };

    static ParseResult parseFrame(const std::string& buffer, size_t startOffset = 0);

    static ParseStatus parseFrameInto(
        const std::string& buffer,
        size_t startOffset,
        std::vector<std::string>& outTokens,
        size_t& outConsumedBytes);

    static bool isRESP(const std::string& input);

    static bool hasCompleteMessage(const std::string& buffer);

    static std::string extractMessage(std::string& buffer);

    static std::vector<std::string> parse(const std::string& input);
};