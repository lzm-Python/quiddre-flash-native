#pragma once

// Firmware package pre-flight: identify, hash and list the contents of an
// official bundle before anything is allowed to touch a handset.

#include <string>
#include <vector>

struct FirmwareReport {
    bool ok = false;
    std::wstring path;
    std::wstring kind;     // Samsung 官方包 | Apple IPSW | 未知
    std::wstring sha256;
    std::wstring md5;
    std::wstring md5State; // 校验通过 | 校验失败 | 无内置校验
    std::wstring verdict;  // 结论, one sentence
    unsigned long long size = 0;
    std::vector<std::wstring> entries;
    std::vector<std::wstring> parts;
    std::vector<std::wstring> models;  // SM-S928B / iPhone15,4 found in entry names
};

FirmwareReport InspectFirmware(const std::wstring& path);
