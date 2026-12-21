// Loopback-only GameLogic fixture. Only this translation unit belongs in a test project.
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
#include <GameSproutHost/ServerHostApi.h>
#include <charconv>
#include <chrono>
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
using Clock = std::chrono::steady_clock;
using Phase = ServerHostPhase;
using State = ServerHostState;
using Status = ServerHostStatus;

struct Game {
    SocketHandle Socket = InvalidSocket;
#if defined(_WIN32)
    bool WinsockStarted = false;
#endif
    bool Open = false;
    bool Draining = false;
    unsigned short PlayerPort = 0; // Network byte order, single loopback participant.
    std::string Instance;
    std::string Session;
    std::string Failure;
    Clock::time_point ReadyAt;
    Clock::time_point DrainedAt;
    std::chrono::milliseconds DrainDelay{};

    ~Game() {
#if defined(_WIN32)
        if (Socket != InvalidSocket) closesocket(Socket);
        if (WinsockStarted) WSACleanup();
#else
        if (Socket != InvalidSocket) close(Socket);
#endif
    }
    std::uint32_t Players() const noexcept { return PlayerPort ? 1u : 0u; }
};

bool ReadDelay(std::string_view value, std::chrono::milliseconds& delay) noexcept {
    if (value.empty()) return false;
    unsigned ms = 0;
    const auto* end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, ms);
    if (result.ec != std::errc{} || result.ptr != end || ms > 60000) return false;
    delay = std::chrono::milliseconds(ms);
    return true;
}

Status StartupStatus(const Game& game) noexcept {
    if (Clock::now() < game.ReadyAt) return {State::Starting};
    if (game.Failure == "init")
        return {State::Failed, 0, "init", "FIXTURE_INIT", "Requested initialization failure"};
    return {State::Ready};
}

void Start(IGRuntime* runtime, const ServerHostLaunch& launch, void*& state, Status& out) noexcept {
    state = nullptr;
    if (!runtime || !runtime->IsScriptExecutionEnabled() || !runtime->GetSceneCount() ||
        launch.InstanceID.empty() || launch.AllocationID.empty() || launch.ProfileID.empty() ||
        launch.BuildID.empty() || launch.LaunchID.empty() || !launch.Generation || launch.HostProtocol != 1) {
        out = {State::Failed, 0, "init", "INVALID_LAUNCH", "Expected an active world and validated launch"};
        return;
    }
    if (launch.ListenHost != "127.0.0.1" || launch.Transport != "udp" || !launch.Port) {
        out = {State::Failed, 0, "bind", "INVALID_LISTENER", "Fixture requires an assigned IPv4 loopback UDP port"};
        return;
    }
    try {
        auto* game = new Game;
        state = game; // Stop also owns partial startup on all subsequent failures.
        game->Instance = launch.InstanceID;
        std::chrono::milliseconds delay{};
        for (const auto& [key, value] : launch.Context) {
            if (key == "sessionRef") game->Session = value;
            if (key == "failStage") game->Failure = value;
            if ((key == "startDelayMs" && !ReadDelay(value, delay)) ||
                (key == "drainDelayMs" && !ReadDelay(value, game->DrainDelay)) ||
                (key == "failStage" && value != "init" && value != "run" && value != "drain")) {
                out = {State::Failed, 0, "init", "INVALID_CONTEXT", "Invalid fixture delay or failure stage"};
                return;
            }
        }
#if defined(_WIN32)
        WSADATA info{};
        const BOOL exclusive = TRUE;
        u_long nonblocking = 1;
        game->WinsockStarted = WSAStartup(MAKEWORD(2, 2), &info) == 0;
        if (game->WinsockStarted) game->Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (game->Socket == InvalidSocket ||
            setsockopt(game->Socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                       reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == -1 ||
            ioctlsocket(game->Socket, FIONBIO, &nonblocking) == -1) {
#else
        game->Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        int nonblocking = 1;
        if (game->Socket == InvalidSocket || ioctl(game->Socket, FIONBIO, &nonblocking) == -1) {
#endif
            out = {State::Failed, 0, "bind", "SOCKET_SETUP", "Cannot create exclusive nonblocking UDP listener"};
            return;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(launch.Port);
        if (bind(game->Socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == -1) {
            const int error = SocketError();
            out = {State::Failed, 0, "bind",
                   error == AddressInUse || error == AccessDenied ? "PORT_IN_USE" : "BIND_FAILED",
                   "Cannot bind assigned UDP port"};
            return;
        }
        game->ReadyAt = Clock::now() + delay;
        out = StartupStatus(*game);
    } catch (...) {
        out = {State::Failed, 0, "init", "FIXTURE_SETUP", "Cannot allocate fixture state"};
    }
}

// Consume only a bounded number of datagrams per host iteration. Before the
// first authorized tick reaches an empty queue, even queued joins are discarded.
bool Pump(Game& game, Phase phase) noexcept {
    for (unsigned n = 0; n != 32; ++n) {
        char bytes[64];
        sockaddr_in peer{};
        AddressLength peerSize = sizeof(peer);
        const int size = recvfrom(game.Socket, bytes, sizeof(bytes), 0,
                                  reinterpret_cast<sockaddr*>(&peer), &peerSize);
        if (size == -1) {
            const int error = SocketError();
            if (error == MessageTooLarge || error == PeerReset) continue;
            if (error != WouldBlock) return false;
            if (phase == Phase::Serving) game.Open = true;
            return true;
        }
        if (peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK) || !peer.sin_port) continue;
        const std::string_view request(bytes, static_cast<std::size_t>(size));
        std::string_view reply;
        if (request == "leave" && peer.sin_port == game.PlayerPort) {
            game.PlayerPort = 0;
            reply = "left";
        } else if (phase == Phase::Serving && game.Open) {
            if (request == "ping") reply = "pong";
            else if (request == "instance") reply = game.Instance;
            else if (request == "sessionRef") reply = game.Session;
            else if (request == "join" && (!game.PlayerPort || game.PlayerPort == peer.sin_port)) {
                game.PlayerPort = peer.sin_port;
                reply = "joined";
            }
        }
        if (!reply.empty() && sendto(game.Socket, reply.data(), static_cast<int>(reply.size()), 0,
                                    reinterpret_cast<const sockaddr*>(&peer), peerSize) == -1 &&
            SocketError() != WouldBlock) return false;
    }
    return true;
}

void Tick(IGRuntime*, void* state, Phase phase, Status& out) noexcept {
    auto& game = *static_cast<Game*>(state);
    if (phase == Phase::Draining) {
        if (!game.Draining) game.DrainedAt = Clock::now() + game.DrainDelay;
        game.Draining = true;
        game.Open = false;
        if (game.Failure == "drain") {
            out = {State::Failed, game.Players(), "drain", "FIXTURE_DRAIN", "Requested drain failure"};
            return;
        }
    } else if (game.Draining || (phase != Phase::Serving && phase != Phase::Starting) ||
               (phase == Phase::Serving && (game.Failure == "run" || StartupStatus(game).State != State::Ready))) {
        out = {State::Failed, game.Players(), "run", "FIXTURE_RUN", "Cannot enter serving phase"};
        return;
    }
    if (!Pump(game, phase)) {
        out = {State::Failed, game.Players(), game.Draining ? "drain" : "run",
               "UDP_IO_FAILED", "Listener I/O failed"};
        return;
    }
    if (game.Draining) {
        const bool done = !game.PlayerPort && Clock::now() >= game.DrainedAt;
        out = {done ? State::Drained : State::Draining, game.Players()};
    } else if (phase == Phase::Serving) {
        out = {State::Ready, game.Players()};
    } else {
        out = StartupStatus(game);
    }
}

void Stop(IGRuntime* runtime, void* state) noexcept {
    delete static_cast<Game*>(state);
    if (runtime) runtime->Log(RuntimeLogLevel::Debug, "ServerHost fixture stopped");
}
}

extern "C" GAMESPROUT_SERVER_HOST_EXPORT
const GameSproutHost::ServerHostAPI* GetGameSproutServerHost() noexcept {
    static constexpr GameSproutHost::ServerHostAPI api{
        GameSproutHost::ServerHostABIVersion, Start, Tick, Stop
    };
    return &api;
}
