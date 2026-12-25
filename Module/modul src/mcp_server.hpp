#pragma once

#include <cstdint>
#include <string>







namespace Mcp
{

void Initialize();

bool IsRunning();
uint16_t Port();
std::string Url();


std::string ClientCommand();




bool RunToolDirect(const std::string& name, const std::string& argumentsJson, std::string& text);
}
