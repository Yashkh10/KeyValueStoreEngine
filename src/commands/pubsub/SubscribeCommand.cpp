#include "SubscribeCommand.h"
#include <utility>

SubscribeCommand::SubscribeCommand(std::string channel)
    : channel(std::move(channel)) {}

std::string SubscribeCommand::execute(CommandContext& ctx) {
    ctx.pubsub.subscribe(channel, ctx.clientSocket);
    return "OK";
}