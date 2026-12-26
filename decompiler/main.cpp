












#include <windows.h>

#include "tovek.hpp"

#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <io.h>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{

std::string WideToUtf8(const std::wstring& wide)
{
    if (wide.empty() || wide.size() > 0x3FFFFFFF)
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0,
                                         nullptr, nullptr);
    if (size <= 0)
        return {};
    std::string out(static_cast<size_t>(size), '\0');
    const int written = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(),
                                            size, nullptr, nullptr);
    if (written != size)
        return {};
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

constexpr std::size_t kMaxInputBytes = 256ull * 1024ull * 1024ull;

bool ReadAll(const std::filesystem::path& path, std::string& out)
{
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec || size > kMaxInputBytes)
        return false;
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return !file.bad() && out.size() <= kMaxInputBytes;
}

bool ReadStdin(std::string& out)
{
    _setmode(_fileno(stdin), _O_BINARY);
    out.clear();
    char buf[65536];
    while (std::cin)
    {
        std::cin.read(buf, sizeof(buf));
        const std::streamsize got = std::cin.gcount();
        if (got > 0)
            out.append(buf, static_cast<std::size_t>(got));
        if (out.size() > kMaxInputBytes)
            return false;
    }
    return !out.empty() && !std::cin.bad();
}

}

int wmain(int argc, wchar_t* argv[])
{
    std::string inputPath;
    std::string outputPath;
    std::filesystem::path inputFsPath;
    std::filesystem::path outputFsPath;
    std::string scriptName;
    std::string flags;
    bool dontReuseVar = false;
    bool haveInput = false;
    bool haveOutput = false;
    bool haveName = false;
    bool haveFlags = false;

    for (int i = 1; i < argc; ++i)
    {
        const std::wstring arg = argv[i];
        auto takeValue = [&](std::string& target) -> bool {
            if (i + 1 >= argc || (argv[i + 1][0] == L'-' && argv[i + 1][1] == L'-'))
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
            haveName = true;
        }
        else if (arg == L"--flags")
        {
            if (!takeValue(flags))
                return 2;
            haveFlags = true;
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
        else if (!haveInput)
        {
            haveInput = true;
            inputPath = WideToUtf8(arg);
            inputFsPath = std::filesystem::path(arg);
        }
        else if (!haveOutput)
        {
            haveOutput = true;
            outputPath = WideToUtf8(arg);
            outputFsPath = std::filesystem::path(arg);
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
    else if (!ReadAll(inputFsPath, bytecode))
    {
        std::fprintf(stderr, "cannot read input file: %s\n", inputPath.c_str());
        return 3;
    }

    if (!haveName && !fromStdin)
        scriptName = WideToUtf8(inputFsPath.stem().wstring());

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

    if (outputPath.empty())
    {
        std::cout << result;
        if (result.empty() || result.back() != '\n')
            std::cout << '\n';
        std::cout.flush();
        return std::cout.good() ? 0 : 3;
    }

    std::ofstream out(outputFsPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        std::fprintf(stderr, "cannot write output file: %s\n", outputPath.c_str());
        return 3;
    }
    out << result;
    if (result.empty() || result.back() != '\n')
        out << '\n';
    out.flush();
    if (!out.good())
        return 3;
    out.close();
    return out.fail() ? 3 : 0;
}
