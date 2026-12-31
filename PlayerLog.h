#pragma once
#include <RuntimeLogApi.h>
#include <iostream>

namespace GPlayer {
class PlayerLog final : public GRuntime::IRuntimeLogListener {
public:
    void OnRuntimeLog(const GRuntime::RuntimeLogRecord& record) override {
        constexpr const char* levels[]{"Debug", "Trace", "Warning", "Error"};
        const auto level = static_cast<unsigned>(record.Level);
        std::cerr << (level < 4 ? levels[level] : "Log") << ' ';
        if (!record.File.empty()) std::cerr << record.File << ':' << record.Line << ' ';
        std::cerr << record.Message << '\n';
    }
};
}
