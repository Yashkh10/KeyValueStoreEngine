#include "RESPParser.h"

#include <cctype>
#include <limits>
#include <string_view>

namespace {

constexpr size_t kMaxHeaderLineLength = 64;
constexpr size_t kMaxArrayCount = 1048576;        // 1M elements
constexpr size_t kMaxBulkLength = 64 * 1024 * 1024; // 64 MiB

bool parseNonNegativeSize(std::string_view text, size_t maxVal, size_t& out){
    if(text.empty()){
        return false;
    }

    size_t value = 0;
    for(unsigned char ch : text){
        if(!std::isdigit(ch)){
            return false;
        }
        size_t digit = static_cast<size_t>(ch - '0');
        if(value > (maxVal - digit) / 10){
            return false;
        }
        value = value * 10 + digit;
    }

    out = value;
    return true;
}

} // namespace

RESPParser::ParseStatus RESPParser::parseFrameInto(
    const std::string& buffer,
    size_t startOffset,
    std::vector<std::string>& outTokens,
    size_t& outConsumedBytes){
    outTokens.clear();
    outConsumedBytes = 0;

    if(startOffset >= buffer.size()){
        return ParseStatus::Incomplete;
    }

    if(buffer[startOffset] != '*'){
        return ParseStatus::Error;
    }

    size_t nl = buffer.find('\n', startOffset + 1);
    if(nl == std::string::npos){
        if(buffer.size() - startOffset > kMaxHeaderLineLength){
            return ParseStatus::Error;
        }
        return ParseStatus::Incomplete;
    }

    if(nl < startOffset + 2 || buffer[nl - 1] != '\r'){
        return ParseStatus::Error;
    }

    std::string_view view(buffer);
    size_t arrayCount = 0;
    if(!parseNonNegativeSize(view.substr(startOffset + 1, nl - 1 - (startOffset + 1)), kMaxArrayCount, arrayCount)){
        return ParseStatus::Error;
    }

    size_t offset = nl + 1;
    if(arrayCount == 0){
        outConsumedBytes = offset - startOffset;
        return ParseStatus::Empty;
    }

    if(outTokens.capacity() < arrayCount){
        outTokens.reserve(arrayCount);
    }

    for(size_t i = 0; i < arrayCount; ++i){
        if(offset >= buffer.size()){
            outTokens.clear();
            return ParseStatus::Incomplete;
        }

        if(buffer[offset] != '$'){
            outTokens.clear();
            return ParseStatus::Error;
        }

        size_t bulkNl = buffer.find('\n', offset + 1);
        if(bulkNl == std::string::npos){
            outTokens.clear();
            if(buffer.size() - offset > kMaxHeaderLineLength){
                return ParseStatus::Error;
            }
            return ParseStatus::Incomplete;
        }

        if(bulkNl < offset + 2 || buffer[bulkNl - 1] != '\r'){
            outTokens.clear();
            return ParseStatus::Error;
        }

        size_t bulkLen = 0;
        if(!parseNonNegativeSize(
                view.substr(offset + 1, bulkNl - 1 - (offset + 1)),
                kMaxBulkLength,
                bulkLen)){
            outTokens.clear();
            return ParseStatus::Error;
        }

        size_t dataStart = bulkNl + 1;
        if(buffer.size() < dataStart || buffer.size() - dataStart < bulkLen + 2){
            outTokens.clear();
            return ParseStatus::Incomplete;
        }

        if(buffer[dataStart + bulkLen] != '\r' || buffer[dataStart + bulkLen + 1] != '\n'){
            outTokens.clear();
            return ParseStatus::Error;
        }

        outTokens.emplace_back(buffer, dataStart, bulkLen);
        offset = dataStart + bulkLen + 2;
    }

    outConsumedBytes = offset - startOffset;
    return ParseStatus::Ok;
}

RESPParser::ParseResult RESPParser::parseFrame(const std::string& buffer, size_t startOffset){
    ParseResult result;
    result.status = parseFrameInto(buffer, startOffset, result.tokens, result.consumedBytes);
    return result;
}

bool RESPParser::isRESP(const std::string& input){
    return !input.empty() && input[0] == '*';
}

std::vector<std::string> RESPParser::parse(const std::string& input){
    ParseResult result = parseFrame(input);
    if(result.status != ParseStatus::Ok){
        return {};
    }
    return result.tokens;
}

bool RESPParser::hasCompleteMessage(const std::string& buffer){
    ParseResult result = parseFrame(buffer);
    return result.status == ParseStatus::Ok || result.status == ParseStatus::Empty;
}

std::string RESPParser::extractMessage(std::string& buffer){
    ParseResult result = parseFrame(buffer);
    if(result.status != ParseStatus::Ok && result.status != ParseStatus::Empty){
        return "";
    }

    std::string message = buffer.substr(0, result.consumedBytes);
    buffer.erase(0, result.consumedBytes);
    return message;
}