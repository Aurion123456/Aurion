#pragma once

#include <string>




namespace VersionGuard
{
struct Result
{
    bool supported = false;
    bool checked = false;
    bool overrideUsed = false;
    std::string actualVersion;
    std::string supportedVersion;
    std::string error;
};

const Result& Evaluate();
const char* Describe(const Result& result);
}
