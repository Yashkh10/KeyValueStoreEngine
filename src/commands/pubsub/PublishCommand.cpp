#include "PublishCommand.h"
#include <utility>

PublishCommand::PublishCommand(std::string channel,std::string message): channel(std::move(channel)), message(std::move(message)) {}

std::string PublishCommand::execute(CommandContext& ctx) {
    ctx.pubsub.publish(channel, message);
    return "OK";
}