#include "Persistence.h"

#include <fstream>
#include <chrono>

Persistence::Persistence(const std::string& filename): filename(filename){
    outFile.open(filename, std::ios::app);

    writerThread = std::thread(
        &Persistence::writerLoop,
        this
    );
}

Persistence::~Persistence(){
    running = false;
    cv.notify_all();

    if(writerThread.joinable())
        writerThread.join();

    if(outFile.is_open())
        outFile.close();
}

void Persistence::append(const std::string& command){
    bool shouldNotify = false;
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        shouldNotify = writeQueue.empty();
        writeQueue.push_back(command);
    }

    if(shouldNotify)
        cv.notify_one();
}

void Persistence::append(std::string&& command){
    bool shouldNotify = false;
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        shouldNotify = writeQueue.empty();
        writeQueue.push_back(std::move(command));
    }

    if(shouldNotify)
        cv.notify_one();
}

void Persistence::writerLoop(){
    std::vector<std::string> batch;
    std::string writeBuffer;
    writeBuffer.reserve(65536);

    while(running){
        {
            std::unique_lock<std::mutex> lock(queueMutex);

            cv.wait_for(
                lock,
                std::chrono::milliseconds(100),
                [this]
                {
                    return !writeQueue.empty()
                           || !running;
                }
            );

            if(!writeQueue.empty()){
                writeQueue.swap(batch);
            }
        }

        if(batch.empty())
            continue;

        writeBuffer.clear();
        for(const auto& cmd : batch){
            writeBuffer.append(cmd);
            writeBuffer.push_back('\n');
        }

        outFile.write(writeBuffer.data(), static_cast<std::streamsize>(writeBuffer.size()));
        outFile.flush();

        batch.clear();
    }

    {
        std::lock_guard<std::mutex> lock(queueMutex);
        writeQueue.swap(batch);
    }

    if(!batch.empty()){
        writeBuffer.clear();
        for(const auto& cmd : batch){
            writeBuffer.append(cmd);
            writeBuffer.push_back('\n');
        }
        outFile.write(writeBuffer.data(), static_cast<std::streamsize>(writeBuffer.size()));
        outFile.flush();
    }
}

std::vector<std::string> Persistence::load(){
    std::vector<std::string> commands;
    std::ifstream inFile(filename);
    std::string line;

    while(std::getline(inFile,line)){
        if(!line.empty())
            commands.push_back(line);
    }

    return commands;
}