#include "StorageEngine.h"
#include <cctype>
#include <limits>
#include <sstream>

namespace {

bool parsePositiveMillis(const std::string& raw, long long& out){
    if(raw.empty()){
        return false;
    }

    long long value = 0;
    constexpr long long kMaxLL = (std::numeric_limits<long long>::max)();
    for(unsigned char ch : raw){
        if(!std::isdigit(ch)){
            return false;
        }
        long long digit = static_cast<long long>(ch - '0');
        if(value > (kMaxLL - digit) / 10){
            return false;
        }
        value = value * 10 + digit;
    }

    out = value;
    return true;
}

} // namespace

StorageEngine::StorageEngine(const std::string& aofFilename): persistence(aofFilename){
    store.reserve(1024);
    recover();
    cleanerThread = std::thread(&StorageEngine::cleanupLoop,this);
}

StorageEngine::~StorageEngine(){
    running = false;
    cv.notify_all();
    if(cleanerThread.joinable()){
        cleanerThread.join();
    }
}

void StorageEngine::set(const std::string& key,const std::string& value){
    uint64_t version;
    {
        std::lock_guard<std::mutex> lock(mtx);
        version = nextVersion++;
        auto& entry = store[key];
        entry.value = value;
        entry.hasExpiry = false;
        entry.version = version;
    }

    std::string record;
    record.reserve(5 + key.size() + value.size());
    record.append("set ");
    record.append(key);
    record.push_back(' ');
    record.append(value);
    persistence.append(std::move(record));
}

void StorageEngine::setWithTTL(const std::string& key,const std::string& value,int ttlSeconds){
    long long expiryMillis;

    {
        std::lock_guard<std::mutex> lock(mtx);

        auto expiry = std::chrono::steady_clock::now() + std::chrono::seconds(ttlSeconds);
        uint64_t version = nextVersion++;

        store[key] = {value,expiry,true,version};
        minHeap.push({expiry,key,version});

        auto expirySystem =std::chrono::system_clock::now()+ std::chrono::seconds(ttlSeconds);
        expiryMillis = std::chrono::duration_cast<std::chrono::milliseconds>(
            expirySystem.time_since_epoch()
        ).count();
    }

    std::string ts = std::to_string(expiryMillis);
    std::string record;
    record.reserve(8 + key.size() + ts.size() + value.size());
    record.append("setex ");
    record.append(key);
    record.push_back(' ');
    record.append(ts);
    record.push_back(' ');
    record.append(value);
    persistence.append(std::move(record));
    cv.notify_one();
}

std::string StorageEngine::get(const std::string& key){
    std::lock_guard<std::mutex> lock(mtx);
    auto it = store.find(key);
    if(it==store.end()){
        return "Data not found";
    }

    if(it->second.hasExpiry &&std::chrono::steady_clock::now()>=it->second.expiryTime){
        store.erase(it);
        return "Data not found";
    }
    return it->second.value;
}

bool StorageEngine::del(const std::string& key){
    bool deleted = false;

    {
        std::lock_guard<std::mutex> lock(mtx);

        auto it = store.find(key);
        if(it != store.end()){
            store.erase(it);
            deleted = true;
        }
    }

    if(deleted){
        std::string record;
        record.reserve(4 + key.size());
        record.append("del ");
        record.append(key);
        persistence.append(std::move(record));
    }

    return deleted;
}

int StorageEngine::ttl(const std::string& key){
    std::lock_guard<std::mutex> lock(mtx);
    auto it = store.find(key);
    if(it==store.end()){
        return -2;
    }

    if(!it->second.hasExpiry){
        return -1;
    }

    auto now = std::chrono::steady_clock::now();
    if(now >= it->second.expiryTime){
        store.erase(it);
        return -2;
    }

    return static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(it->second.expiryTime - now).count());
}

void StorageEngine::cleanupExpired(){
    std::lock_guard<std::mutex> lock(mtx);
    auto now = std::chrono::steady_clock::now();
    while(!minHeap.empty()){
        const auto& node = minHeap.top();
        if(node.expiryTime > now){
            break;
        }

        auto it = store.find(node.key);
        if(it != store.end() &&it->second.hasExpiry &&it->second.version == node.version){
            store.erase(it);
        }
        minHeap.pop();
    }
}

void StorageEngine::cleanupLoop(){
    while(running){
        cleanupExpired();
        std::unique_lock<std::mutex> lock(mtx);
        cv.wait_for(lock,std::chrono::seconds(1),[this]{
            return !running.load();
        });
    }
}

void StorageEngine::recover(){
    auto commands = persistence.load();

    for(const auto& command : commands){
        std::stringstream ss(command);
        std::string operation;
        if(!(ss>>operation)){
            continue;
        }

        if(operation=="set"){
            std::string key;
            std::string value;

            if(!(ss>>key)){
                continue;
            }
            if(!std::getline(ss,value)){
                continue;
            }

            if(!value.empty() && value[0]==' '){
                value.erase(0,1);
            }

            uint64_t version = nextVersion++;

            store[key] = {value,{},false,version};
        }
        else if(operation=="setex"){
            std::string key;
            std::string expiryRaw;
            long long expiryMillis = 0;

            if(!(ss>>key>>expiryRaw)){
                continue;
            }
            if(!parsePositiveMillis(expiryRaw, expiryMillis)){
                continue;
            }

            std::string value;
            if(!std::getline(ss,value)){
                continue;
            }
            if(!value.empty() && value[0]==' '){
                value.erase(0,1);
            }

            auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()
            ).count();

            if(expiryMillis <= nowMs){
                continue;
            }

            long long remainingMs = expiryMillis - nowMs;
            auto nowSteady = std::chrono::steady_clock::now();
            auto maxRemainingMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                (std::chrono::steady_clock::time_point::max)() - nowSteady
            ).count();

            if(remainingMs > maxRemainingMs){
                continue;
            }

            auto expirySteady = nowSteady + std::chrono::milliseconds(remainingMs);
            uint64_t version = nextVersion++;

            store[key] = {value,expirySteady,true,version};
            minHeap.push({expirySteady,key,version});
        }
        else if(operation=="del"){
            std::string key;
            if(!(ss>>key)){
                continue;
            }
            store.erase(key);
        }
    }
}