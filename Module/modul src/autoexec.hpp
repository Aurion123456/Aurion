#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace AutoExec
{
struct ScriptEntry
{
    std::string name;
    std::string fullPath;
    uint64_t placeId = 0;
    bool enabled = true;
};



void Initialize();



std::size_t RunForCurrentGame(uint64_t placeId = 0);



std::vector<ScriptEntry> ListScripts(uint64_t currentPlaceId = 0);


bool SetScriptEnabled(const std::string& fullPath, bool enabled);


bool SaveScript(const std::string& name, const std::string& content, uint64_t placeId = 0);


bool ReadScript(const std::string& fullPath, std::string& outSource);
}
