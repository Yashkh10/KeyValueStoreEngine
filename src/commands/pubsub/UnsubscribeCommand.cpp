#include "UnsubscribeCommand.h"
#include <utility>

UnsubscribeCommand::UnsubscribeCommand(std::string channel)
    : channel(std::move(channel)) {}

std::string UnsubscribeCommand::execute(CommandContext& ctx) {
    ctx.pubsub.unsubscribe(channel, ctx.clientSocket);
    return "OK";
}