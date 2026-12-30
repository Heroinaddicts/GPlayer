#include "LocalMultiplayer.h"
#include "../Replication/GameLogicSymbol.h"
#if !defined(_WIN32)
#include <cerrno>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <charconv>
#include <cmath>
#include <iostream>

namespace GPlayer {
namespace {
bool Identifier(std::string_view value) {
    return !value.empty() && value.size() <= 96 &&
        value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == std::string_view::npos;
}

template<class T>
bool Positive(std::string_view text, T& number) {
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, number);
    return result.ec == std::errc{} && result.ptr == end && number;
}
}

bool LocalClientOptions::Parse(std::string_view argument, std::string& error) {
    if (argument == "--multiplayer") {
        if (Enabled) {
            error = "Duplicate Player argument: --multiplayer";
            return false;
        }
        Enabled = true;
        return true;
    }
    const auto equal = argument.find('=');
    if (equal != std::string_view::npos) {
        const auto key = argument.substr(0, equal);
        const auto value = argument.substr(equal + 1);
        if (key == "--host" && Launch.Host.empty() && IsGameIPv4(value)) Launch.Host = value;
        else if (key == "--port" && !Launch.Port && Positive(value, Launch.Port)) return true;
        else if (key == "--transport" && Launch.Transport.empty() && (value == "udp" || value == "tcp"))
            Launch.Transport = value;
        else if (key == "--instance" && Launch.InstanceID.empty() && Identifier(value)) Launch.InstanceID = value;
        else if (key == "--player-id" && !Login.PlayerId && Admission::Number(value, Login.PlayerId)) return true;
        else if (key == "--login-attempt" && !Login.Attempt && Admission::Number(value, Login.Attempt)) return true;
        else if (key == "--client-index" && !Launch.ClientIndex && Positive(value, Launch.ClientIndex)) return true;
        else if (key == "--server-name" && ServerName.empty() && !value.empty() &&
                 std::none_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; }))
            ServerName = value;
        else {
            error = "Unknown Player argument or invalid/duplicate multiplayer option: " + std::string(key);
            return false;
        }
        return true;
    }
    error = "Unknown Player argument: " + std::string(argument);
    return false;
}

bool LocalClientOptions::Validate(bool headless, std::string& error) const {
    if (!Enabled) {
        if (Launch.Host.empty() && !Launch.Port && Launch.Transport.empty() &&
            Launch.InstanceID.empty() && !Launch.ClientIndex && ServerName.empty() && !Login.PlayerId && !Login.Attempt) return true;
        error = "Client options require --multiplayer";
    } else if (bool(Login.PlayerId) != bool(Login.Attempt)) {
        error = "--player-id and --login-attempt must be specified together";
    } else if (headless && !ServerName.empty()) {
        error = "--server-name requires a windowed multiplayer client";
    } else if (Launch.Host.empty() || !Launch.Port || Launch.Transport.empty() ||
               Launch.InstanceID.empty() || !Launch.ClientIndex) {
        error = "Expected --host=A.B.C.D --port=N --transport=udp|tcp --instance=ID --client-index=N";
    } else if (Launch.Host != "127.0.0.1" && Launch.Transport != "udp") {
        error = "Remote multiplayer requires --transport=udp";
    } else {
        return true;
    }
    return false;
}

bool LocalMultiplayer::Resolve(void* library, const GameSproutHost::ClientHostLaunch& launch, std::string& error) {
    using namespace GameSproutHost;
    const auto driver = ResolveMultiplayerDriver(library);
    if (driver == MultiplayerDriver::VersionMismatch) {
        error = "GameLogic Framework replication version mismatch. Rebuild GameLogic with the matching Player and Server SDK.";
        return false;
    }
    if (driver == MultiplayerDriver::Invalid) {
        error = "Conflicting project and Framework multiplayer host exports";
        return false;
    }
    if (driver == MultiplayerDriver::Framework) {
        if (launch.Transport != "udp") {
            error = "Framework multiplayer requires --transport=udp";
            return false;
        }
        _Replication = std::make_unique<LocalReplicationClient>();
    } else {
        if (launch.Host != "127.0.0.1") {
            error = "Remote game connections require Framework replication";
            return false;
        }
        const auto get = library ? reinterpret_cast<fGetClientHost>(
            GameLogicSymbol(library, ClientHostEntryName)) : nullptr;
        _Api = get ? get() : nullptr;
        if (!_Api || _Api->Version != ClientHostABIVersion || !_Api->Start || !_Api->Tick || !_Api->Stop) {
#if defined(_WIN32)
            error = "Multiplayer requires GameLogic.dll with a valid GetGameSproutClientHost export";
#else
            error = "Multiplayer requires libGameLogic.dylib with a valid GetGameSproutClientHost export";
#endif
            return false;
        }
    }
#if defined(_WIN32)
    _Input = GetStdHandle(STD_INPUT_HANDLE);
    if (!_Input || _Input == INVALID_HANDLE_VALUE || GetFileType(_Input) != FILE_TYPE_PIPE) {
#else
    struct stat info{};
    if (fstat(STDIN_FILENO, &info) != 0 || !S_ISFIFO(info.st_mode)) {
#endif
        error = "Multiplayer requires a launcher input pipe";
        return false;
    }
    return true;
}

bool LocalMultiplayer::Prepare(GRuntime::IGRuntime& runtime, GRuntime::IScene& scene,
    const GRuntime::ResourceReference& asset, const GameSproutHost::ClientHostLaunch& launch,
    GRuntime::PhysicsBackend backend, std::uint32_t simulationHz, Admission::Login login,
    IJoinResources* resources, std::string& error) {
    if (!_Replication) return true;
    _ReplacementLine = "GS_CLIENT_REPLACED " + std::to_string(launch.ClientIndex) + " " +
                       std::string(launch.InstanceID) + " " + Admission::Format(login);
    return _Replication->Start(runtime, scene, asset, launch, backend, simulationHz, login, resources, error);
}

std::uint64_t LocalMultiplayer::JoinProgress() const noexcept {
    return _Replication ? _Replication->JoinProgress() : 0;
}

bool LocalMultiplayer::NeedsExecution() const noexcept {
    return _Replication && _Replication->NeedsExecution();
}

bool LocalMultiplayer::ExecutionStarted(std::string& error) {
    if (_Replication) return _Replication->ExecutionStarted(error);
    error = "Deferred execution requires Framework replication";
    return false;
}

bool LocalMultiplayer::HasControl() const noexcept {
    return _Connected && _Replication && _Replication->HasControl();
}

double LocalMultiplayer::ClientPredictionRate() {
    return _Replication ? _Replication->ClientPredictionRate() : 1.0;
}

bool LocalMultiplayer::Start(GRuntime::IGRuntime& runtime,
    const GameSproutHost::ClientHostLaunch& launch, std::string& error) {
    const auto identity = std::to_string(launch.ClientIndex) + " " + std::string(launch.InstanceID);
    _ConnectedLine = "GS_CLIENT_CONNECTED " + identity;
    if (_Replication) {
        _ProgressPrefix = "GS_CLIENT_SYNC_PROGRESS " + identity + " ";
        return true;
    }
    GameSproutHost::ClientHostStatus status;
    _Started = true;
    _Api->Start(&runtime, launch, _State, status);
    return Apply(status, error);
}

void LocalMultiplayer::CancelInput() {
    if (_Replication) _Replication->CancelInput();
}

void LocalMultiplayer::EnableLatencyMeasurement(bool enabled) {
    _MeasureLatency = enabled;
    if (_Replication) _Replication->EnableLatencyMeasurement(enabled);
    if (!enabled) _ProjectRtt.reset();
}

std::optional<double> LocalMultiplayer::RoundTripMilliseconds() const {
    if (!_Connected || !_MeasureLatency) return std::nullopt;
    if (_Replication) return _Replication->RoundTripMilliseconds();
    if (!_ProjectRtt || std::chrono::steady_clock::now() - _ProjectSampleTime >= std::chrono::seconds(3))
        return std::nullopt;
    return _ProjectRtt;
}

bool LocalMultiplayer::Receive(std::string& error) {
    GameSproutHost::ClientHostStatus status;
    const auto before = _Replication->JoinProgress();
    if (!_Replication->Receive(status, error)) return false;
    if (_Replication->CheckingReplacement()) return true;
    if (_Replication->Replaced()) {
        if (std::cout << _ReplacementLine << std::endl) return true;
        error = "Cannot notify multiplayer launcher of replacement";
        return false;
    }
    const auto progress = _Replication->JoinProgress();
    if (progress != before && status.State == GameSproutHost::ClientHostState::Connecting) {
        const auto now = std::chrono::steady_clock::now();
        if (progress == 1 || now >= _NextProgress) {
            if (!(std::cout << _ProgressPrefix + std::to_string(progress) << std::endl)) {
                error = "Cannot notify multiplayer launcher";
                return false;
            }
            _NextProgress = now + std::chrono::seconds(1);
        }
    }
    return Apply(status, error);
}

bool LocalMultiplayer::Send(std::string& error) {
    return _Replication->Send(error);
}

bool LocalMultiplayer::TickProject(GRuntime::IGRuntime& runtime, std::string& error) {
    GameSproutHost::ClientHostStatus status;
    _Api->Tick(&runtime, _State, status);
    return Apply(status, error);
}

bool LocalMultiplayer::Apply(const GameSproutHost::ClientHostStatus& status, std::string& error) {
    using State = GameSproutHost::ClientHostState;
    if (status.State == State::Connecting && !_Connected) return true;
    if (status.State == State::Connected) {
        if (_MeasureLatency && !_Replication && std::isfinite(status.RoundTripMilliseconds) &&
            status.RoundTripMilliseconds >= 0) {
            _ProjectRtt = status.RoundTripMilliseconds;
            _ProjectSampleTime = std::chrono::steady_clock::now();
        }
        if (!_Connected) {
            _Connected = true;
            if (!(std::cout << _ConnectedLine << std::endl)) {
                error = "Cannot notify multiplayer launcher";
                return false;
            }
        }
        return true;
    }
    error = "Multiplayer client failed: ";
    error += status.State == State::Failed && Identifier(status.Code) ? status.Code : "INVALID_CLIENT_STATUS";
    return false;
}

// Editor owns the write end of an anonymous pipe. Never block the SDL loop
// waiting for a full line, and never let a disconnected parent orphan a player.
bool LocalMultiplayer::PollStop(bool& close, std::string& error) {
    char buffer[16];
#if defined(_WIN32)
    DWORD available = 0, count = 0;
    if (!PeekNamedPipe(_Input, nullptr, 0, nullptr, &available, nullptr) ||
        (available && !ReadFile(_Input, buffer, (std::min<DWORD>)(available, sizeof(buffer)), &count, nullptr))) {
        const DWORD code = GetLastError();
        if (code == ERROR_BROKEN_PIPE || code == ERROR_PIPE_NOT_CONNECTED || code == ERROR_NO_DATA || code == ERROR_HANDLE_EOF) {
            close = true;
            return true;
        }
        error = "Cannot read multiplayer launcher pipe";
        return false;
    }
#else
    // The launcher pipe has one reader. Drain pending bytes even on POLLHUP.
    pollfd input{STDIN_FILENO, POLLIN, 0};
    const int ready = poll(&input, 1, 0);
    if (ready == 0 || (ready < 0 && errno == EINTR)) return true;
    if (ready < 0 || !(input.revents & (POLLIN | POLLHUP))) {
        error = "Cannot poll multiplayer launcher pipe";
        return false;
    }
    const auto count = read(STDIN_FILENO, buffer, sizeof(buffer));
    if (count < 0) {
        if (errno == EINTR || errno == EAGAIN) return true;
        error = "Cannot read multiplayer launcher pipe";
        return false;
    }
    if (!count) {
        close = true;
        return true;
    }
#endif
    for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i) {
        if (buffer[i] == '\n' && (_Command == "stop" || _Command == "stop\r")) {
            close = true;
            return true;
        }
        if (_Command.size() == 5 || buffer[i] == '\n') {
            error = "Invalid multiplayer launcher command";
            return false;
        }
        _Command.push_back(buffer[i]);
    }
    return true;
}

void LocalMultiplayer::Stop(GRuntime::IGRuntime* runtime) {
    _Connected = false;
    _MeasureLatency = false;
    _ProjectRtt.reset();
    _Replication.reset();
    if (!_Started) return;
    _Started = false;
    _Api->Stop(runtime, _State);
    _State = nullptr;
    _Api = nullptr;
}
}
