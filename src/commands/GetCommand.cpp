#include "GetCommand.h"
#include <utility>

GetCommand::GetCommand(std::string key): key(std::move(key)) {}

std::string GetCommand::execute(CommandContext& ctx) {
    return ctx.storage.get(key);
}