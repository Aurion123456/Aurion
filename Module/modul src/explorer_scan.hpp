#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>




struct explorer_scan_node_t
{
    int parent = -1;
    std::string name;
    std::string class_name;
    uint64_t address = 0;
};

struct explorer_scan_result_t
{
    std::vector<explorer_scan_node_t> nodes;
    bool ok = false;
    bool truncated = false;
    uint64_t build_ms = 0;
    int name_kind = -1;
    uint64_t name_offset = 0;
};




explorer_scan_result_t explorer_scan_datamodel(size_t maxNodes, const std::atomic<bool>* cancel = nullptr);




bool explorer_verify_class(uint64_t address, const std::string& expected_class_name);
