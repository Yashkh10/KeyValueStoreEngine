#include "CommandFactory.h"

#include "SetCommand.h"
#include "SetWithTTLCommand.h"
#include "GetCommand.h"
#include "DelCommand.h"
#include "TTLCommand.h"
#include "QuitCommand.h"
#include "InvalidCommand.h"
#include "pubsub/UnsubscribeCommand.h"
#include "pubsub/SubscribeCommand.h"
#include "pubsub/PublishCommand.h"

#include <cctype>
#include <limits>
#include <memory>

namespace {

bool parsePositiveTTL(const std::string& raw, int& out){
    if(raw.empty()){
        return false;
    }

    long long value = 0;
    constexpr long long kMaxInt = (std::numeric_limits<int>::max)();
    for(unsigned char ch : raw){
        if(!std::isdigit(ch)){
            return false;
        }
        long long digit = static_cast<long long>(ch - '0');
        if(value > (kMaxInt - digit) / 10){
            return false;
        }
        value = value * 10 + digit;
    }

    if(value <= 0){
        return false;
    }

    out = static_cast<int>(value);
    return true;
}

} // namespace

std::unique_ptr<ICommand> CommandFactory::createCommand(const CommandData& data){
    CommandData copy = data;
    return createCommand(std::move(copy));
}

std::unique_ptr<ICommand> CommandFactory::createCommand(CommandData&& data){
    if(data.operation=="set"){
        if(data.args.size() != 2)
            return std::make_unique<InvalidCommand>();

        return std::make_unique<SetCommand>(std::move(data.args[0]),std::move(data.args[1]));
    }

    if(data.operation=="setex"){
        if(data.args.size() != 3)
            return std::make_unique<InvalidCommand>();

        int ttlSeconds = 0;
        if(!parsePositiveTTL(data.args[1], ttlSeconds))
            return std::make_unique<InvalidCommand>();

        return std::make_unique<SetWithTTLCommand>(std::move(data.args[0]),std::move(data.args[2]),ttlSeconds);
    }

    if(data.operation=="get"){
        if(data.args.size() != 1)
            return std::make_unique<InvalidCommand>();

        return std::make_unique<GetCommand>(std::move(data.args[0]));
    }

    if(data.operation=="del"){
        if(data.args.size() != 1)
            return std::make_unique<InvalidCommand>();

        return std::make_unique<DelCommand>(std::move(data.args[0]));
    }

    if(data.operation=="ttl"){
        if(data.args.size() != 1)
            return std::make_unique<InvalidCommand>();

        return std::make_unique<TTLCommand>(std::move(data.args[0]));
    }

    if(data.operation=="quit"){
        return std::make_unique<QuitCommand>();
    }

    if(data.operation=="subscribe"){
        if(data.args.size() != 1)
            return std::make_unique<InvalidCommand>();

        return std::make_unique<SubscribeCommand>(std::move(data.args[0]));
    }

    if(data.operation=="publish"){
        if(data.args.size() != 2)
            return std::make_unique<InvalidCommand>();

        return std::make_unique<PublishCommand>(std::move(data.args[0]),std::move(data.args[1]));
    }

    if(data.operation=="unsubscribe"){
        if(data.args.size() != 1)
            return std::make_unique<InvalidCommand>();

        return std::make_unique<UnsubscribeCommand>(std::move(data.args[0]));
    }

    return std::make_unique<InvalidCommand>();
}