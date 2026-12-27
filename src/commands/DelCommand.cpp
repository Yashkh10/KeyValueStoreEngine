#include "DelCommand.h"
#include <utility>

DelCommand::DelCommand(std::string key): key(std::move(key)) {}

std::string DelCommand::execute(CommandContext& ctx) {
    bool deleted = ctx.storage.del(key);
    if(deleted){
        return "Deleted";
    }
    return "Data not found";
}