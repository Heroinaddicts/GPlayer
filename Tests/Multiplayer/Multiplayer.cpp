// Copy only this file into Assets. Both processes use the same project library.
// This local UDP demonstration has no authentication and never binds off loopback.
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#else
#include <cerrno>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include <GameSproutHost/ClientHostApi.h>
#include <GameSproutHost/ServerHostApi.h>
#include <array>
#include <charconv>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif

namespace {
using namespace GRuntime;
using namespace GameSproutHost;
// Keep this fixture self-contained when copied into a project's Assets.
#if defined(_WIN32)
using SocketHandle = SOCKET;
using AddressLength = int;
constexpr auto InvalidSocket = INVALID_SOCKET;
constexpr int AddressInUse = WSAEADDRINUSE, AccessDenied = WSAEACCES;
constexpr int MessageTooLarge = WSAEMSGSIZE, PeerReset = WSAECONNRESET, WouldBlock = WSAEWOULDBLOCK;
int SocketError() noexcept { return WSAGetLastError(); }
#else
using SocketHandle = int;
using AddressLength = socklen_t;
constexpr int InvalidSocket = -1;
constexpr int AddressInUse = EADDRINUSE, AccessDenied = EACCES;
constexpr int MessageTooLarge = EMSGSIZE, PeerReset = ECONNRESET, WouldBlock = EWOULDBLOCK;
int SocketError() noexcept {
    // Connected UDP may report an absent peer via ICMP before the host timeout.
    return errno == ECONNREFUSED ? PeerReset : errno;
}
#endif
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Phase = ServerHostPhase;
using ServerState = ServerHostState;
using ClientState = ClientHostState;
constexpr auto Timeout = 5s;
constexpr auto Heartbeat = 500ms;
constexpr auto Retry = 150ms;

template<class T>
bool PositiveNumber(std::string_view text, T& value) {
    if (text.empty() || text.front() == '0') return false;
    const auto* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end && value > 0;
}

bool ValidInstance(std::string_view id) {
    return !id.empty() && id.size() <= 96 && id.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == std::string_view::npos;
}

sockaddr_in LocalAddress(std::uint16_t port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    return address;
}

struct Endpoint {
    SocketHandle Handle = InvalidSocket;
#if defined(_WIN32)
    bool Started = false;
#endif

    Endpoint() = default;
    Endpoint(const Endpoint&) = delete;
    Endpoint& operator=(const Endpoint&) = delete;
    ~Endpoint() {
#if defined(_WIN32)
        if (Handle != InvalidSocket) closesocket(Handle);
        if (Started) WSACleanup();
#else
        if (Handle != InvalidSocket) close(Handle);
#endif
    }

    bool Open(std::uint16_t port) {
#if defined(_WIN32)
        WSADATA data{};
        Started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        if (!Started) return false;
#endif
        const auto address = LocalAddress(port);
        Handle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#if defined(_WIN32)
        const BOOL exclusive = TRUE;
        u_long nonblocking = 1;
        return Handle != InvalidSocket &&
            setsockopt(Handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                       reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == 0 &&
            ioctlsocket(Handle, FIONBIO, &nonblocking) == 0 &&
#else
        int nonblocking = 1;
        return Handle != InvalidSocket && ioctl(Handle, FIONBIO, &nonblocking) == 0 &&
#endif
            bind(Handle, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    }
};

struct Player {
    std::uint32_t Index = 0;
    unsigned short Port = 0; // Peer's UDP source port, network byte order.
    Clock::time_point Seen;
};

struct Server {
    Endpoint Socket;
    std::string Instance;
    std::array<Player, 64> Members{};
    bool Authorized = false;
    bool Draining = false;

    std::uint32_t Count() const {
        std::uint32_t n = 0;
        for (const auto& member : Members) if (member.Index) ++n;
        return n;
    }

    std::string Request(std::string_view message, unsigned short port, Clock::time_point now) {
        if (Authorized) {
            if (message == "ping") return "pong";
            if (message == "instance") return Instance;
            if (message == "players") return std::to_string(Count());
        }
        const bool leave = message.starts_with("leave ");
        if (!leave && !(Authorized && message.starts_with("join "))) return {};
        message.remove_prefix(leave ? 6 : 5);
        const auto space = message.find(' ');
        if (space == std::string_view::npos) return {};
        if (message.substr(0, space) != Instance) return leave ? "" : "wrong-instance";
        auto number = message.substr(space + 1);
        if (!leave) {
            const auto split = number.find(' ');
            std::uint64_t sequence = 0;
            if (split == std::string_view::npos || !PositiveNumber(number.substr(split + 1), sequence))
                return {};
            number = number.substr(0, split);
        }
        std::uint32_t index = 0;
        if (!PositiveNumber(number, index)) return {};

        Player* available = nullptr;
        for (auto& member : Members) {
            if (!member.Index) {
                if (!available) available = &member;
                continue;
            }
            if (member.Index != index && member.Port != port) continue;
            if (member.Index != index || member.Port != port) return leave ? "" : "in-use";
            if (leave) {
                member = {};
                return "left";
            }
            member.Seen = now;
            return "joined " + std::string(message);
        }
        if (leave) return {};
        if (!available) return "full";
        *available = {index, port, now};
        return "joined " + std::string(message);
    }

    bool Poll(Phase phase) {
        const auto now = Clock::now();
        for (auto& member : Members)
            if (member.Index && now - member.Seen >= Timeout) member = {};
        // Drop queued packets until the first authorized tick sees an empty queue.
        // Always bound work per tick so the host can keep reporting progress.
        for (unsigned i = 0; i < 64; ++i) {
            char buffer[256];
            sockaddr_in peer{};
            AddressLength length = sizeof(peer);
            const int n = recvfrom(Socket.Handle, buffer, sizeof(buffer), 0,
                                   reinterpret_cast<sockaddr*>(&peer), &length);
            if (n == -1) {
                const int error = SocketError();
                if (error == MessageTooLarge || error == PeerReset) continue;
                if (error != WouldBlock) return false;
                Authorized = phase == Phase::Serving;
                return true;
            }
            if ((!Authorized && !Draining) || peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK) || !peer.sin_port)
                continue;
            const auto response = Request({buffer, static_cast<std::size_t>(n)}, peer.sin_port, now);
            if (!response.empty() &&
                sendto(Socket.Handle, response.data(), static_cast<int>(response.size()), 0,
                       reinterpret_cast<const sockaddr*>(&peer), length) == -1 &&
                SocketError() != WouldBlock) return false;
        }
        return true;
    }
};

void StartServer(IGRuntime* runtime, const ServerHostLaunch& launch,
                 void*& state, ServerHostStatus& out) noexcept {
    state = nullptr;
    if (!runtime || !runtime->IsScriptExecutionEnabled() || !runtime->GetSceneCount() ||
        !ValidInstance(launch.InstanceID) || launch.HostProtocol != 1 || !launch.Generation ||
        launch.LaunchID.empty() || launch.AllocationID.empty() || launch.ProfileID.empty() || launch.BuildID.empty()) {
        out = {ServerState::Failed, 0, "init", "INVALID_LAUNCH", "Expected an active world and valid launch"};
        return;
    }
    if (launch.Transport != "udp" || launch.ListenHost != "127.0.0.1" || !launch.Port) {
        out = {ServerState::Failed, 0, "bind", "INVALID_LISTENER", "Expected assigned loopback UDP endpoint"};
        return;
    }
    try {
        auto server = std::make_unique<Server>();
        server->Instance = launch.InstanceID;
        if (!server->Socket.Open(launch.Port)) {
            const int error = SocketError();
            out = {ServerState::Failed, 0, "bind",
                   error == AddressInUse || error == AccessDenied ? "PORT_IN_USE" : "BIND_FAILED",
                   "Cannot bind assigned UDP endpoint"};
            return;
        }
        state = server.release();
        out = {ServerState::Ready};
    } catch (...) {
        out = {ServerState::Failed, 0, "init", "SERVER_SETUP", "Cannot initialize UDP server"};
    }
}

void TickServer(IGRuntime*, void* state, Phase phase, ServerHostStatus& out) noexcept {
    auto& server = *static_cast<Server*>(state);
    if (phase == Phase::Draining) server.Draining = true;
    if ((server.Draining && phase != Phase::Draining) || (server.Authorized && phase == Phase::Starting) ||
        (phase != Phase::Starting && phase != Phase::Serving && phase != Phase::Draining)) {
        out = {ServerState::Failed, server.Count(), "run", "INVALID_PHASE", "Invalid host transition"};
        return;
    }
    if (phase != Phase::Serving) server.Authorized = false;
    try {
        if (server.Poll(phase)) {
            const auto count = server.Count();
            out = {server.Draining ? (count ? ServerState::Draining : ServerState::Drained) : ServerState::Ready,
                   count};
            return;
        }
    } catch (...) {}
    out = {ServerState::Failed, server.Count(), server.Draining ? "drain" : "run",
           "SERVER_IO", "Cannot process local UDP packets"};
}

void StopServer(IGRuntime*, void* state) noexcept { delete static_cast<Server*>(state); }

struct Client {
    Endpoint Socket;
    std::string Join;
    std::string Joined;
    std::string Leave;
    bool Connected = false;
    Clock::time_point LastAck;
    Clock::time_point NextSend;

    // Keep enough send times for all retries inside Timeout. A delayed reply
    // can still match its own send even after another retry has gone out.
    std::array<Clock::time_point, 1 + Timeout / Retry> Sent{};
    std::uint64_t Issued = 0;
    std::uint64_t Confirmed = 0;

    bool SendJoin() noexcept {
        char message[256];
        if (Join.size() >= sizeof(message)) return false;
        std::memcpy(message, Join.data(), Join.size());
        const auto sequence = Issued + 1;
        const auto encoded = std::to_chars(message + Join.size(), message + sizeof(message), sequence);
        if (!sequence || encoded.ec != std::errc{}) return false;
        const auto length = static_cast<int>(encoded.ptr - message);
        const auto sent = Clock::now();
        const auto n = send(Socket.Handle, message, length, 0);
        if (n == -1) {
            const int error = SocketError();
            return error == WouldBlock || error == PeerReset;
        }
        if (n != length) return false;
        Issued = sequence;
        Sent[sequence % Sent.size()] = sent;
        return true;
    }

    void Acknowledge(std::string_view tag, double& milliseconds) noexcept {
        std::uint64_t sequence = 0;
        if (!PositiveNumber(tag, sequence) || sequence <= Confirmed || sequence > Issued ||
            Issued - sequence >= Sent.size()) return;
        const auto now = Clock::now();
        const auto elapsed = now - Sent[sequence % Sent.size()];
        if (elapsed >= Timeout) return;
        Confirmed = sequence;
        Connected = true;
        LastAck = now;
        milliseconds = std::chrono::duration<double, std::milli>(elapsed).count();
    }
};

void StartClient(IGRuntime* runtime, const ClientHostLaunch& launch,
                 void*& state, ClientHostStatus& out) noexcept {
    state = nullptr;
    if (!runtime || !runtime->IsScriptExecutionEnabled() || !runtime->GetSceneCount() ||
        launch.Host != "127.0.0.1" || !launch.Port || launch.Transport != "udp" ||
        !ValidInstance(launch.InstanceID) || !launch.ClientIndex) {
        out = {ClientState::Failed, "INVALID_LAUNCH", "Expected a world, local UDP endpoint, instance and client index"};
        return;
    }
    try {
        auto client = std::make_unique<Client>();
        const std::string identity = std::string(launch.InstanceID) + " " + std::to_string(launch.ClientIndex);
        client->Join = "join " + identity + " ";
        client->Joined = "joined " + identity + " ";
        client->Leave = "leave " + identity;
        const auto peer = LocalAddress(launch.Port);
        // UDP connect limits incoming datagrams to the exact assigned server.
        if (!client->Socket.Open(0) || connect(client->Socket.Handle,
                reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) == -1) {
            out = {ClientState::Failed, "CLIENT_SOCKET", "Cannot open local UDP client"};
            return;
        }
        client->LastAck = client->NextSend = Clock::now();
        state = client.release();
        out = {ClientState::Connecting};
    } catch (...) {
        out = {ClientState::Failed, "CLIENT_SETUP", "Cannot initialize UDP client"};
    }
}

void TickClient(IGRuntime*, void* state, ClientHostStatus& out) noexcept {
    auto& client = *static_cast<Client*>(state);
    double milliseconds = -1.0;
    for (unsigned i = 0; i < 16; ++i) {
        char bytes[256];
        const int n = recv(client.Socket.Handle, bytes, sizeof(bytes), 0);
        if (n == -1) {
            const int error = SocketError();
            if (error == WouldBlock) break;
            if (error == PeerReset || error == MessageTooLarge) continue;
            out = {ClientState::Failed, "CLIENT_RECEIVE", "UDP receive failed"};
            return;
        }
        const std::string_view response(bytes, static_cast<std::size_t>(n));
        if (response.starts_with(client.Joined)) {
            client.Acknowledge(response.substr(client.Joined.size()), milliseconds);
        } else if (response == "wrong-instance" || response.starts_with("joined ")) {
            out = {ClientState::Failed, "INSTANCE_MISMATCH", "UDP peer rejected or mismatched the requested identity"};
            return;
        } else if (response == "in-use" || response == "full") {
            out = {ClientState::Failed, "JOIN_REJECTED", "Client index already in use or server full"};
            return;
        }
    }
    const auto now = Clock::now();
    if (now - client.LastAck >= Timeout) {
        out = {ClientState::Failed, client.Connected ? "CONNECTION_LOST" : "CONNECT_TIMEOUT",
               "No matching UDP acknowledgement for five seconds"};
        return;
    }
    if (now >= client.NextSend) {
        if (!client.SendJoin()) {
            out = {ClientState::Failed, "CLIENT_SEND", "UDP send failed"};
            return;
        }
        client.NextSend = now + (client.Connected ? Heartbeat : Retry);
    }
    out = {client.Connected ? ClientState::Connected : ClientState::Connecting, {}, {}, milliseconds};
}

void StopClient(IGRuntime*, void* state) noexcept {
    std::unique_ptr<Client> client(static_cast<Client*>(state));
    // A lost leave is bounded by the server timeout.
    if (client) send(client->Socket.Handle, client->Leave.data(), static_cast<int>(client->Leave.size()), 0);
}
}

extern "C" GAMESPROUT_CLIENT_HOST_EXPORT
const GameSproutHost::ClientHostAPI* GetGameSproutClientHost() noexcept {
    static constexpr GameSproutHost::ClientHostAPI api{
        GameSproutHost::ClientHostABIVersion, StartClient, TickClient, StopClient};
    return &api;
}

extern "C" GAMESPROUT_SERVER_HOST_EXPORT
const GameSproutHost::ServerHostAPI* GetGameSproutServerHost() noexcept {
    static constexpr GameSproutHost::ServerHostAPI api{
        GameSproutHost::ServerHostABIVersion, StartServer, TickServer, StopServer};
    return &api;
}
