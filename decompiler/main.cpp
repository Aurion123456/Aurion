// decompiler.exe - standalone Luau bytecode -> source CLI.
// Same Tovek V3 FFI (not/third_party/tovek/tovek_ffi.lib) and the same retry
// logic as Miscellaneous::Tovek::Request inside Module.dll
// (Module/modul src/core/decompiler/tovek.cpp), so output matches the in-game decompile().
//
// Usage:
//   decompiler.exe <input.bin> [output.lua]
//                  [--name <scriptName>] [--flags <flags>] [--dont-reuse-var]
//   decompiler.exe -                (read bytecode from stdin, write to stdout)
//
// Exit codes: 0 ok, 1 decompile failed, 2 usage, 3 IO error.
// Get bytecode files in-game with getscriptbytecode(script) / writefile().

#include <windows.h>

#include "core/decompiler/tovek.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{

std::string WideToUtf8(const std::wstring& wide)
{
    if (wide.empty())
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0,
                                         nullptr, nullptr);
    if (size <= 0)
        return {};
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), size, nullptr,
                        nullptr);
    return out;
}

void PrintUsage()
{
    std::fprintf(stderr,
                 "usage: decompiler.exe <input.bin> [output.lua] [--name <scriptName>] "
                 "[--flags <flags>] [--dont-reuse-var]\n"
                 "       decompiler.exe -    (stdin -> stdout)\n"
                 "exit: 0 ok, 1 decompile failed, 2 usage, 3 io\n");
}

bool ReadAll(const std::filesystem::path& path, std::string& out)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

bool ReadStdin(std::string& out)
{
    out.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
    return std::cin.good() || out.size() > 0;
}

} // namespace

int wmain(int argc, wchar_t* argv[])
{
    std::string inputPath;
    std::string outputPath;
    std::string scriptName;
    std::string flags;
    bool dontReuseVar = false;

    for (int i = 1; i < argc; ++i)
    {
        const std::wstring arg = argv[i];
        auto takeValue = [&](std::string& target) -> bool {
            if (i + 1 >= argc)
            {
                std::fprintf(stderr, "missing value after %ls\n", argv[i]);
                return false;
            }
            target = WideToUtf8(argv[++i]);
            return true;
        };
        if (arg == L"--name")
        {
            if (!takeValue(scriptName))
                return 2;
        }
        else if (arg == L"--flags")
        {
            if (!takeValue(flags))
                return 2;
        }
        else if (arg == L"--dont-reuse-var")
        {
            dontReuseVar = true;
        }
        else if (arg == L"--help" || arg == L"-h" || arg == L"/?")
        {
            PrintUsage();
            return 0;
        }
        else if (!arg.empty() && arg[0] == L'-' && arg != L"-")
        {
            std::fprintf(stderr, "unknown option: %ls\n", argv[i]);
            PrintUsage();
            return 2;
        }
        else if (inputPath.empty())
        {
            inputPath = WideToUtf8(arg);
        }
        else if (outputPath.empty())
        {
            outputPath = WideToUtf8(arg);
        }
        else
        {
            std::fprintf(stderr, "unexpected argument: %ls\n", argv[i]);
            PrintUsage();
            return 2;
        }
    }

    if (inputPath.empty())
    {
        PrintUsage();
        return 2;
    }

    std::string bytecode;
    const bool fromStdin = inputPath == "-";
    if (fromStdin)
    {
        if (!ReadStdin(bytecode))
        {
            std::fprintf(stderr, "failed to read stdin\n");
            return 3;
        }
    }
    else if (!ReadAll(inputPath, bytecode))
    {
        std::fprintf(stderr, "cannot read input file: %s\n", inputPath.c_str());
        return 3;
    }

    if (scriptName.empty() && !fromStdin)
        scriptName = std::filesystem::path(inputPath).stem().string();

    std::unordered_map<std::string, std::string> headers;
    if (!flags.empty())
        headers["x-decompile-flags"] = flags;
    if (dontReuseVar)
        headers["x-dont-reuse-var"] = "true";

    int status = 0;
    const std::string result = Miscellaneous::Tovek::Request(bytecode, scriptName, status, headers);
    if (status != 200)
    {
        std::fprintf(stderr, "decompile failed (status %d): %s\n", status, result.c_str());
        return 1;
    }

    if (outputPath.empty() || fromStdin)
    {
        std::cout << result;
        if (result.empty() || result.back() != '\n')
            std::cout << '\n';
        std::cout.flush();
        return std::cout.good() ? 0 : 3;
    }

    std::ofstream out(outputPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        std::fprintf(stderr, "cannot write output file: %s\n", outputPath.c_str());
        return 3;
    }
    out << result;
    if (result.empty() || result.back() != '\n')
        out << '\n';
    return out.good() ? 0 : 3;
}
