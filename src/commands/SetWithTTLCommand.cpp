#include "SetWithTTLCommand.h"
#include <utility>

SetWithTTLCommand::SetWithTTLCommand(std::string key,std::string value,int ttlSeconds): key(std::move(key)),value(std::move(value)),
ttlSeconds(ttlSeconds){}

std::string SetWithTTLCommand::execute(CommandContext& ctx){
    ctx.storage.setWithTTL(key,value,ttlSeconds);
    return "OK";
}