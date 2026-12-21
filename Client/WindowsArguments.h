#pragma once

#include <windows.h>
#include <string>
#include <vector>

namespace GPlayer {
// The narrow CRT argv uses the active ANSI code page. Keep the launcher's
// full UTF-16 server label, including characters outside that code page.
class WindowsArguments {
    std::vector<std::string> _Storage;
    std::vector<char*> _Views;
public:
    char** Read(int argc, wchar_t** wide) {
        _Storage.resize(argc);
        _Views.resize(argc + 1);
        for (int i = 0; i < argc; ++i) {
            const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide[i], -1,
                                                  nullptr, 0, nullptr, nullptr);
            if (!bytes) return nullptr;
            auto& text = _Storage[i];
            text.resize(bytes);
            if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide[i], -1,
                                    text.data(), bytes, nullptr, nullptr) != bytes) return nullptr;
            _Views[i] = text.data();
        }
        return _Views.data();
    }
};
}
