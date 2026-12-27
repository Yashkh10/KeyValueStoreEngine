#include "SetCommand.h"
#include <utility>

SetCommand::SetCommand(std::string key, std::string value): key(std::move(key)), value(std::move(value)) {}

std::string SetCommand::execute(CommandContext& ctx){
    ctx.storage.set(key, value);

    return "OK";
}