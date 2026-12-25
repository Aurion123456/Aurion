#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace Execution
{




enum class ResultCode : uint8_t
{
    Success = 0,
    CompileFailed,
    LoadFailed,
    RuntimeFailed,
    Cancelled,
    InvalidState
};

struct Result
{
    ResultCode code = ResultCode::Success;
    std::string error;

    bool ok() const
    {
        return code == ResultCode::Success;
    }
};

struct CompileInfo
{
    double compileMs = 0.0;
    double loadMs = 0.0;
    size_t sourceBytes = 0;
    size_t bytecodeBytes = 0;
    bool cacheHit = false;
};

using ResultCallback = std::function<void(const Result&)>;
}
