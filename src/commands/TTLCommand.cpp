#include "TTLCommand.h"
#include <utility>

TTLCommand::TTLCommand(std::string key): key(std::move(key)){}

std::string TTLCommand::execute(CommandContext& ctx){
    return std::to_string(ctx.storage.ttl(key));
}