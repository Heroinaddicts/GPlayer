#include "HostingHttp.h"
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <netinet/in.h>
#include <optional>
#include <poll.h>
#include <stdexcept>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

namespace GPlayer {
namespace {
using namespace std::chrono;
using Deadline = steady_clock::time_point;
constexpr std::size_t MaxHeader = 16384, MaxBody = 16384;

struct Socket {
    int Handle = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
    ~Socket() { if (Handle >= 0) ::close(Handle); }

    bool Wait(short event, Deadline until) const {
        pollfd descriptor{Handle, event, 0};
        for (;;) {
            const auto remaining = ceil<milliseconds>(until - steady_clock::now());
            if (remaining <= 0ms) return false;
            const auto ready = ::poll(&descriptor, 1, static_cast<int>(remaining.count()));
            if (ready < 0 && errno == EINTR) continue;
            // On hang-up recv still has to drain any queued bytes.
            return ready > 0 && (descriptor.revents & (event | POLLHUP));
        }
    }

    bool Connect(unsigned short port, Deadline until) const {
        if (Handle < 0) return false;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(port);
        if (::connect(Handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) return true;
        if (errno != EINPROGRESS || !Wait(POLLOUT, until)) return false;
        int error = 0;
        socklen_t size = sizeof(error);
        return ::getsockopt(Handle, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && !error;
    }

    bool Send(std::string_view bytes, Deadline until) const {
        while (!bytes.empty()) {
            if (!Wait(POLLOUT, until)) return false;
            const auto sent = ::send(Handle, bytes.data(), bytes.size(), MSG_NOSIGNAL);
            if (sent < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (sent <= 0) return false;
            bytes.remove_prefix(sent);
        }
        return true;
    }
};

unsigned ParseHeader(std::string_view header, std::optional<std::size_t>& length) {
    constexpr auto invalid = "Invalid controller HTTP response";
    const auto first = header.find("\r\n");
    if (first == header.npos || first < 12 || (first > 12 && header[12] != ' ') ||
        (!header.starts_with("HTTP/1.0 ") && !header.starts_with("HTTP/1.1 ")))
        throw std::runtime_error(invalid);
    unsigned status = 0;
    const auto parsed = std::from_chars(header.data() + 9, header.data() + 12, status);
    if (parsed.ec != std::errc{} || parsed.ptr != header.data() + 12 || status < 100 || status > 599)
        throw std::runtime_error(invalid);
    header.remove_prefix(first + 2);
    while (!header.empty()) {
        const auto end = header.find("\r\n");
        const auto colon = header.find(':');
        if (end == header.npos || !colon || colon >= end) throw std::runtime_error(invalid);
        const auto is = [&](std::string_view field) {
            return colon == field.size() && ::strncasecmp(header.data(), field.data(), colon) == 0;
        };
        // A response to HTTP/1.0 is delimited by Content-Length or EOF.
        if (is("Transfer-Encoding")) throw std::runtime_error(invalid);
        if (is("Content-Length")) {
            auto value = header.substr(colon + 1, end - colon - 1);
            const auto begin = value.find_first_not_of(" \t");
            if (length || begin == value.npos) throw std::runtime_error(invalid);
            const auto last = value.data() + value.find_last_not_of(" \t") + 1;
            std::size_t count = 0;
            const auto size = std::from_chars(value.data() + begin, last, count);
            if (size.ec != std::errc{} || size.ptr != last || count > MaxBody)
                throw std::runtime_error(invalid);
            length = count;
        }
        header.remove_prefix(end + 2);
    }
    return status;
}

unsigned Receive(const Socket& socket, std::string& response, Deadline until) {
    std::optional<std::size_t> length;
    unsigned status = 0;
    response.clear();
    while (socket.Wait(POLLIN, until)) {
        char bytes[2048];
        const auto count = ::recv(socket.Handle, bytes, sizeof(bytes), 0);
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (count <= 0) return count == 0 && !length ? status : 0;
        response.append(bytes, count);
        if (!status) {
            const auto end = response.find("\r\n\r\n");
            if ((end == response.npos ? response.size() : end + 4) > MaxHeader)
                throw std::runtime_error("Oversized controller HTTP header");
            if (end == response.npos) continue;
            status = ParseHeader(std::string_view(response).substr(0, end + 2), length);
            if (status != 200 && status != 409) return status;
            response.erase(0, end + 4);
        }
        if (response.size() > length.value_or(MaxBody)) throw std::runtime_error("Oversized controller response");
        if (length && response.size() == *length) return status;
    }
    return 0;
}
}

void HostingHttp::Open(unsigned short port, const std::string& instance, const std::string& token) {
    Port = port;
    Path = "/v1/instances/" + instance + "/";
    Headers = " HTTP/1.0\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\nConnection: close\r\n"
              "Authorization: Bearer " + token + "\r\nContent-Type: application/json\r\nContent-Length: ";
}

unsigned long HostingHttp::Post(std::wstring_view action, const std::string& body, std::string& response,
                               Deadline limit) const {
    const auto now = steady_clock::now();
    if (limit <= now) return 0;
    const auto until = std::min(limit, now + 500ms);
    Socket socket;
    if (!socket.Connect(Port, until)) return 0;
    const auto request = "POST " + Path + std::string(action.begin(), action.end()) + Headers +
                         std::to_string(body.size()) + "\r\n\r\n" + body;
    if (!socket.Send(request, until)) return 0;
    return Receive(socket, response, until);
}
}
