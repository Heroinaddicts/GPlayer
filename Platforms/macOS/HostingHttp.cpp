#include "HostingHttp.h"
#include <curl/curl.h>
#include <algorithm>
#include <memory>
#include <stdexcept>

namespace GPlayer {
namespace {
struct CurlRuntime {
    CurlRuntime() {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
            throw std::runtime_error("Cannot initialize server HTTP");
    }
    ~CurlRuntime() { curl_global_cleanup(); }
};

struct ReplyBuffer {
    std::string& Bytes;
    bool Failed = false;

    static size_t Write(char* data, size_t size, size_t count, void* context) noexcept {
        auto& buffer = *static_cast<ReplyBuffer*>(context);
        if (size && count <= (16384 - buffer.Bytes.size()) / size) {
            try {
                buffer.Bytes.append(data, count * size);
                return count * size;
            } catch (...) {}
        }
        buffer.Failed = true;
        return 0;
    }
};
}

void HostingHttp::Open(unsigned short port, const std::string& instance, const std::string& token) {
    static const CurlRuntime runtime;
    Base = "http://127.0.0.1:" + std::to_string(port) + "/v1/instances/" + instance + "/";
    Authorization = "Authorization: Bearer " + token;
}

unsigned long HostingHttp::Post(std::wstring_view action, const std::string& body, std::string& response,
    std::chrono::steady_clock::time_point limit) const {
    using namespace std::chrono;
    const auto timeout = std::min(500ms, ceil<milliseconds>(limit - steady_clock::now()));
    if (timeout <= 0ms) return 0;
    const auto url = Base + std::string(action.begin(), action.end());
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
        curl_slist_append(nullptr, "Content-Type: application/json"), curl_slist_free_all);
    if (!headers || !curl_slist_append(headers.get(), Authorization.c_str())) throw std::bad_alloc();
    ReplyBuffer buffer{response};
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> request(curl_easy_init(), curl_easy_cleanup);
    if (!request) throw std::runtime_error("Cannot initialize server request");
    const auto set = [&](CURLoption option, auto value) {
        if (curl_easy_setopt(request.get(), option, value) != CURLE_OK)
            throw std::runtime_error("Cannot configure server request");
    };
    set(CURLOPT_URL, url.c_str());
    set(CURLOPT_PROXY, "");
    set(CURLOPT_FOLLOWLOCATION, 0L);
    set(CURLOPT_NOSIGNAL, 1L);
    set(CURLOPT_TIMEOUT_MS, static_cast<long>(timeout.count()));
    set(CURLOPT_HTTPHEADER, headers.get());
    set(CURLOPT_POSTFIELDS, body.c_str());
    set(CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    set(CURLOPT_WRITEFUNCTION, &ReplyBuffer::Write);
    set(CURLOPT_WRITEDATA, &buffer);
    const auto result = curl_easy_perform(request.get());
    if (buffer.Failed) throw std::runtime_error("Cannot buffer server response within size limit");
    long status = 0;
    if (result != CURLE_OK || curl_easy_getinfo(request.get(), CURLINFO_RESPONSE_CODE, &status) != CURLE_OK)
        return 0;
    return static_cast<unsigned long>(status);
}
}
