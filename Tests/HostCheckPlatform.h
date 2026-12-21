#pragma once

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#else
#include <netinet/in.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "GRuntimeExport.h"

namespace HostCheck {
#if defined(_WIN32)
using SocketHandle = SOCKET;
using AddressLength = int;
using Library = HMODULE;
constexpr auto InvalidSocket = INVALID_SOCKET;
inline void CloseSocket(SocketHandle handle) { closesocket(handle); }
inline int DescriptorCount(SocketHandle) { return 0; }
inline Library Load(const std::filesystem::path& path) {
    return LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
}
inline auto Symbol(Library library, const char* name) { return GetProcAddress(library, name); }
inline bool Unload(Library library) { return FreeLibrary(library) != 0; }
#else
using SocketHandle = int;
using AddressLength = socklen_t;
using Library = void*;
constexpr int InvalidSocket = -1;
inline void CloseSocket(SocketHandle handle) { close(handle); }
inline int DescriptorCount(SocketHandle handle) { return handle + 1; }

// Darwin can return from sendto before loopback delivery. Follow a pre-admission
// packet with a marker on the same socket and interface. Wait for the marker
// before advancing the host phase, without consuming any server response.
inline bool LoopbackMarkerReceived(SocketHandle handle) {
    sockaddr_in local{};
    socklen_t size = sizeof(local);
    if (getsockname(handle, reinterpret_cast<sockaddr*>(&local), &size) != 0) return false;
    constexpr char marker = '!';
    if (sendto(handle, &marker, 1, 0, reinterpret_cast<const sockaddr*>(&local), size) != 1) return false;
    pollfd descriptor{handle, POLLIN, 0};
    if (poll(&descriptor, 1, 1000) != 1) return false;
    sockaddr_in sender{};
    char bytes[2];
    return recvfrom(handle, bytes, sizeof(bytes), MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&sender), &size) == 1 &&
           bytes[0] == marker && sender.sin_port == local.sin_port && sender.sin_addr.s_addr == local.sin_addr.s_addr;
}
inline Library Load(const std::filesystem::path& path) {
#if defined(__APPLE__)
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
#else
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}
inline auto Symbol(Library library, const char* name) { return dlsym(library, name); }
inline bool Unload(Library library) { return dlclose(library) == 0; }
#endif
}
