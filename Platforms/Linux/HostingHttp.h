#pragma once

#include <chrono>
#include <string>
#include <string_view>

namespace GPlayer {
class HostingHttp {
    unsigned short Port = 0;
    std::string Path, Headers;
public:
    void Open(unsigned short port, const std::string& instance, const std::string& token);
    unsigned long Post(std::wstring_view action, const std::string& body, std::string& response,
        std::chrono::steady_clock::time_point limit) const;
};
}
