#include "LocalReplication.h"
#include "Admission.h"
#include "ReliableUdpLink.h"
#include <GameSproutFramework/Players.h>
#include <GameSproutFramework/Replication.h>
#include <GameSproutFramework/ReplicationApi.h>
#include "GameLogicSymbol.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <deque>
#include <map>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace GPlayer {
using namespace GameSproutHost;
using namespace GRuntime;
namespace {
using Clock = std::chrono::steady_clock;
using Link = ReliableUdpLink;
using Event = ReliableUdpEvent;
using EventType = ReliableUdpEventType;
using Bytes = std::vector<std::uint8_t>;
using Session = GameSproutFramework::ReplicationSession;
constexpr auto JoinDeadline = std::chrono::seconds(15);
constexpr auto MaxSeats = GameSproutFramework::MaxPlayers;
constexpr unsigned CallsPerTick = 8; // per direction, per connection
constexpr unsigned MaxQueuedRequests = 32;
static_assert(MaxSeats <= Link::MaxPeers);
static_assert(Link::MaxFrameBytes >= GameSproutFramework::MaxReplicationFrameBytes);
static_assert(Link::MaxQueuedBytes >= GameSproutFramework::MaxReplicationFrameBytes + Admission::Ready.size());

// Request handlers and reply callbacks can synchronously raise scene events.
// A nested host tick must not drain the link or dispose a live session.
struct TickScope {
    bool& Active;
    explicit TickScope(bool& active) : Active(active) { Active = true; }
    ~TickScope() { Active = false; }
};

std::span<const std::uint8_t> BytesOf(std::string_view text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

// Host diagnostics never enter the replicated world. Only the nonzero
// sequence travels, so the two machines need no shared time base.
using ProbeFrame = std::array<std::uint8_t, 12>;
constexpr std::string_view Ping = "PING", Pong = "PONG";

ProbeFrame Probe(std::string_view kind, std::uint64_t sequence) {
    ProbeFrame frame{};
    std::copy(kind.begin(), kind.end(), frame.begin());
    for (auto i = frame.size(); i > kind.size(); sequence >>= 8)
        frame[--i] = static_cast<std::uint8_t>(sequence);
    return frame;
}

std::uint64_t ProbeSequence(const Bytes& frame, std::string_view kind) {
    if (frame.size() != ProbeFrame{}.size() || !std::equal(kind.begin(), kind.end(), frame.begin())) return 0;
    std::uint64_t sequence = 0;
    for (auto i = kind.size(); i < frame.size(); ++i) sequence = (sequence << 8) | frame[i];
    return sequence;
}

class LatencyProbe {
    static constexpr auto Period = std::chrono::milliseconds(500);
    static constexpr auto Expiry = std::chrono::seconds(3);
    bool _Enabled = false, _Waiting = false;
    std::uint64_t _Sequence = 0;
    Clock::time_point _Next{}, _Sent{}, _Received{};
    std::optional<double> _Sample;
public:
    void Enable(bool enabled) noexcept {
        if (_Enabled == enabled) return;
        _Enabled = enabled;
        _Waiting = false;
        _Next = {};
        _Sample.reset();
        // Keep the sequence across toggles. An earlier reply may still arrive.
    }

    bool TrySend(Link& link, std::uint32_t peer) {
        if (!_Enabled) return false;
        const auto now = Clock::now();
        if (now < _Next || (_Waiting && now - _Sent < Expiry)) return false;
        _Next = now + Period;
        if (!++_Sequence) ++_Sequence;
        _Sent = now;
        _Waiting = link.Send(peer, Probe(Ping, _Sequence));
        return _Waiting;
    }

    void Receive(std::uint64_t sequence) noexcept {
        if (!_Waiting || sequence != _Sequence) return;
        _Waiting = false;
        const auto now = Clock::now();
        if (now - _Sent >= Expiry) return;
        _Received = now;
        _Sample = std::chrono::duration<double, std::milli>(now - _Sent).count();
    }

    std::optional<double> Sample() const noexcept {
        if (!_Sample || Clock::now() - _Received >= Expiry) return std::nullopt;
        return _Sample;
    }
};

bool Failure(std::string& error, std::string_view detail) {
    error.assign(detail);
    return false;
}

}

MultiplayerDriver ResolveMultiplayerDriver(void* library) {
    if (!library) return MultiplayerDriver::Project;
    const auto entry = reinterpret_cast<unsigned (*)() noexcept>(
        GameLogicSymbol(library, "GetGameSproutFrameworkReplicationVersion"));
    // An unmarked project may implement only the host relevant to this build.
    if (!entry) return MultiplayerDriver::Project;
    const bool server = GameLogicSymbol(library, ServerHostEntryName) != nullptr;
    const bool client = GameLogicSymbol(library, ClientHostEntryName) != nullptr;
    if (server && client) return MultiplayerDriver::Project;
    if (server || client) return MultiplayerDriver::Invalid;
    if (entry() != GameSproutFramework::ReplicationModuleVersion) return MultiplayerDriver::VersionMismatch;
    return MultiplayerDriver::Framework;
}

bool IsGameIPv4(std::string_view remaining) {
    for (int i = 0; i < 4; ++i) {
        const auto dot = remaining.find('.');
        if ((dot == remaining.npos) != (i == 3)) return false;
        const auto octet = remaining.substr(0, dot);
        if (octet.empty() || octet.size() > 3 || (octet.size() > 1 && octet.front() == '0')) return false;
        const auto end = octet.data() + octet.size();
        unsigned number = 0;
        const auto parsed = std::from_chars(octet.data(), end, number);
        if (parsed.ec != std::errc{} || parsed.ptr != end || number > 255) return false;
        if ((!i && (!number || number >= 224)) || (i == 3 && number == 255)) return false;
        if (i < 3) remaining.remove_prefix(dot + 1);
    }
    return true;
}

struct LocalReplicationServer::Impl {
    struct Connection {
        std::uint32_t Seat = 0;
        bool Rejected = false;
        bool WaitingForAck = false;
        bool Admitted = false;
        std::uint64_t PendingPong = 0;
        Clock::time_point Deadline = Clock::now() + JoinDeadline;
        std::deque<Bytes> Inbound;
        std::size_t PendingBytes = 0;
        unsigned PendingRequests = 0;

        bool Queue(Bytes& bytes) {
            if (Inbound.size() >= Link::MaxQueuedFrames || bytes.size() > Link::MaxQueuedBytes - PendingBytes)
                return false;
            if (Session::IsRequestFrame(bytes) && ++PendingRequests > MaxQueuedRequests) return false;
            PendingBytes += bytes.size();
            Inbound.push_back(std::move(bytes));
            return true;
        }

        bool Expired(Clock::time_point now) const {
            return (!Admitted || WaitingForAck) && now >= Deadline;
        }
    };
    Link Channel;
    Session World;
    bool Ticking = false;
    bool AdmissionQueued = false;
    std::string Prefix;
    PhysicsBackend Backend{};
    std::map<std::uint32_t, Connection> Connections;

    void Drop(std::uint32_t id) {
        const auto record = Connections.find(id);
        if (record == Connections.end()) return;
        if (record->second.Seat) World.RemovePeer(record->second.Seat);
        Connections.erase(record);
        Channel.Disconnect(id);
    }

    bool Receive(std::uint32_t id, Connection& connection, const Bytes& bytes) {
        std::string detail;
        if (!connection.Seat) {
            if (connection.Rejected || bytes.empty()) return false;
            const std::string_view hello(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            const auto request = Admission::ParseHello(Prefix, hello, MaxSeats);
            if (!request) return false;
            if (request->Backend != Backend) {
                // Disconnect would discard the queued diagnostic. Hold no
                // seat or baseline while the peer closes or the join expires.
                if (!Channel.Send(id, BytesOf(Admission::Mismatch))) return false;
                AdmissionQueued = true;
                connection.Rejected = true;
                return true;
            }
            const auto seat = request->Seat;
            if (std::any_of(Connections.begin(), Connections.end(),
                [seat](const auto& pair) { return pair.second.Seat == seat; })) return false;
            if (!World.AddPeer(seat, detail)) return false;
            connection.Seat = seat;
            return true;
        }
        if (const auto sequence = ProbeSequence(bytes, Ping)) {
            if (!connection.Admitted) return false;
            connection.PendingPong = sequence;
            return true;
        }
        if (Session::IsInputFrame(bytes))
            return connection.Admitted && World.ApplyInputFrame(connection.Seat, bytes, detail);
        if (Session::IsCommandFrame(bytes))
            return connection.Admitted && World.ApplyCommandFrame(connection.Seat, bytes, detail);
        if (Session::IsClockFrame(bytes))
            return connection.Admitted && World.ApplyClockFrame(connection.Seat, bytes, detail);
        if (Session::IsRequestFrame(bytes))
            return connection.Admitted && World.ApplyRequestFrame(connection.Seat, bytes, detail);

        bool confirmedInitial = false;
        if (!World.Ack(connection.Seat, bytes, detail, confirmedInitial)) return false;
        // A valid duplicate must not release a later frame or reset its deadline.
        connection.WaitingForAck = World.HasPendingFrame(connection.Seat);
        if (!connection.Admitted && confirmedInitial) {
            // The client reports Connected only after this round trip. A transport
            // connection or a queued snapshot alone is insufficient.
            if (!World.AdmitPeer(connection.Seat, detail)) return false;
            if (!Channel.Send(id, BytesOf(Admission::Ready))) return false;
            AdmissionQueued = true;
            connection.Admitted = true;
        }
        return true;
    }

    bool Dispatch(std::uint32_t id, Connection& connection) {
        unsigned calls = 0;
        while (!connection.Inbound.empty()) {
            const auto& frame = connection.Inbound.front();
            if (Session::IsRequestFrame(frame)) {
                if (calls == CallsPerTick) break;
                ++calls;
                --connection.PendingRequests;
            }
            if (connection.Expired(Clock::now()) || !Receive(id, connection, frame)) return false;
            connection.PendingBytes -= frame.size();
            connection.Inbound.pop_front();
        }
        return true;
    }
};

LocalReplicationServer::LocalReplicationServer() : _Impl(std::make_unique<Impl>()) {}
LocalReplicationServer::~LocalReplicationServer() = default;

ServerHostStatus LocalReplicationServer::Start(IGRuntime& runtime, IScene& scene,
    const ResourceReference& asset, const ServerHostLaunch& launch, std::string_view directIPv4) {
    if (launch.Transport != "udp" || launch.ListenHost != "127.0.0.1" || !launch.Port || launch.InstanceID.empty())
        return {ServerHostState::Failed, 0, "init", "REPLICATION_REQUIRES_UDP"};
    auto& state = *_Impl;
    state.Prefix = Admission::HelloPrefix(launch.InstanceID, asset.Guid, asset.LocalID);
    state.Backend = runtime.GetProjectSettings().PhysicsBackend;
    const bool listening = directIPv4.empty() ? state.Channel.Listen(launch.Port, MaxSeats)
                                             : state.Channel.ListenDirect(directIPv4, launch.Port, MaxSeats);
    if (!listening)
        return {ServerHostState::Failed, 0, "bind", "REPLICATION_BIND_FAILED"};
    std::string detail;
    if (!state.World.BeginServer(runtime, scene, asset.Guid, detail))
        return {ServerHostState::Failed, 0, "init", "REPLICATION_START_FAILED"};
    return {ServerHostState::Starting};
}

bool LocalReplicationServer::Receive(ServerHostPhase phase, std::string& error) {
    auto& state = *_Impl;
    if (state.Ticking) return Failure(error, "Server replication tick already running");
    TickScope scope(state.Ticking);
    if (phase != ServerHostPhase::Serving) return true;
    state.Channel.Pump();
    if (!state.Channel.Port()) return Failure(error, "REPLICATION_LISTENER_FAILED");
    Event event;
    while (state.Channel.Poll(event)) {
        if (event.Type == EventType::Connected) {
            state.Connections.try_emplace(event.Peer);
        } else if (event.Type == EventType::Disconnected) {
            state.Drop(event.Peer);
        } else {
            const auto peer = state.Connections.find(event.Peer);
            if (peer != state.Connections.end() && !peer->second.Queue(event.Data))
                state.Drop(event.Peer);
        }
    }
    // A burst defers only its own connection. Preserve stream order across
    // requests, inputs and ACKs, then capture outcomes for all recipients.
    for (auto it = state.Connections.begin(); it != state.Connections.end();) {
        auto& [id, connection] = *it++;
        if (!state.Dispatch(id, connection)) state.Drop(id);
    }
    return true;
}

bool LocalReplicationServer::Send(ServerHostPhase phase, ServerHostStatus& status, std::string& error) {
    auto& state = *_Impl;
    if (state.Ticking) return Failure(error, "Server replication tick already running");
    TickScope scope(state.Ticking);
    status.Players = 0;
    if (phase == ServerHostPhase::Draining) {
        state.Channel.Close();
        state.World.Reset();
        state.Connections.clear();
        state.AdmissionQueued = false;
        status.State = ServerHostState::Drained;
        return true;
    }
    // Bind is synchronous. The first receive or a later completion can still
    // release the listener. Never advertise a world with a closed endpoint.
    if (phase == ServerHostPhase::Starting) state.Channel.Pump();
    if (!state.Channel.Port()) {
        status = {ServerHostState::Failed, 0, phase == ServerHostPhase::Starting ? "init" : "run",
                  "REPLICATION_LISTENER_FAILED"};
        return true;
    }
    // Observe authored members even before Hosting allows admission. Otherwise
    // a node removed before the first connection could reappear for late joins.
    if (!state.World.RefreshServer(error)) return false;
    status.State = ServerHostState::Ready;
    if (phase != ServerHostPhase::Serving) return true;
    const auto now = Clock::now();
    Bytes frame;
    bool flush = std::exchange(state.AdmissionQueued, false);
    for (auto it = state.Connections.begin(); it != state.Connections.end();) {
        auto& [id, connection] = *it++;
        if (connection.Expired(now)) {
            state.Drop(id);
            continue;
        }
        // Never enqueue the same snapshot twice. A stalled peer holds one
        // bounded frame and cannot impede the other peers' baselines.
        if (connection.Seat && !connection.WaitingForAck) {
            frame.clear();
            if (!state.World.Build(connection.Seat, frame, error)) return false;
            if (!frame.empty()) {
                if (!state.Channel.Send(id, frame)) {
                    state.Drop(id);
                    continue;
                }
                connection.WaitingForAck = true;
                flush = true;
                // All replacement snapshots share the original join deadline.
                if (connection.Admitted) connection.Deadline = now + JoinDeadline;
            }
        }
        // A pending world ACK does not stall player updates or replies.
        if (connection.Admitted) {
            // Publish the roster and control generation before the matching
            // command result and one-shot effects. Do not skip an earlier
            // rejected enqueue and continue with a later gameplay frame.
            bool sent = true;
            for (const auto build : {&Session::BuildPlayerFrame, &Session::BuildCommandStateFrame}) {
                frame.clear();
                if (!(state.World.*build)(connection.Seat, frame, error)) return false;
                if (frame.empty()) continue;
                sent = state.Channel.Send(id, frame);
                if (!sent) break;
                flush = true;
            }
            for (const auto build : {&Session::BuildEventFrame, &Session::BuildReplyFrame}) {
                for (unsigned i = 0; sent && i < CallsPerTick; ++i) {
                    frame.clear();
                    if (!(state.World.*build)(connection.Seat, frame, error)) return false;
                    if (frame.empty()) break;
                    sent = state.Channel.Send(id, frame);
                    if (sent) flush = true;
                }
            }
            if (!sent) {
                state.Drop(id);
                continue;
            }
            // Time samples and HUD diagnostics use this same ordered link
            // after all gameplay traffic. A full queue may skip a sample.
            frame.clear();
            if (!state.World.BuildClockFrame(connection.Seat, frame, error)) return false;
            if (!frame.empty() && state.Channel.Send(id, frame)) flush = true;
            if (connection.PendingPong) {
                if (state.Channel.Send(id, Probe(Pong, connection.PendingPong))) flush = true;
                connection.PendingPong = 0;
            }
            ++status.Players;
        }
    }
    // Send only queues data. Try writing corrections before the next fixed
    // step, after all peers have queued their frames in order. Any new events
    // stay in the bounded link queue for the next dispatch.
    if (flush) {
        state.Channel.Pump();
        if (!state.Channel.Port())
            status = {ServerHostState::Failed, 0, "run", "REPLICATION_LISTENER_FAILED"};
    }
    return true;
}

struct LocalReplicationClient::Impl {
    Link Channel;
    Session World;
    LatencyProbe Latency;
    bool Ticking = false;
    bool ControlQueued = false;
    std::string Endpoint;
    std::string Hello;
    std::uint32_t Connection = 0;
    enum class Stage { Connecting, Snapshot, Confirming, Active } Current = Stage::Connecting;
    Clock::time_point Deadline{};

    bool LinkFailure(std::string& error, std::string_view reason) const {
        error = "Game UDP " + Endpoint + ": ";
        error.append(reason);
        return false;
    }
};

LocalReplicationClient::LocalReplicationClient() : _Impl(std::make_unique<Impl>()) {}
LocalReplicationClient::~LocalReplicationClient() = default;

bool LocalReplicationClient::Start(IGRuntime& runtime, IScene& scene, const ResourceReference& asset,
                                    const ClientHostLaunch& launch, std::string& error) {
    if (launch.Transport != "udp" || !IsGameIPv4(launch.Host) || !launch.Port || launch.InstanceID.empty() ||
        !launch.ClientIndex || launch.ClientIndex > MaxSeats)
        return Failure(error, "Framework replication requires an IPv4 reliable UDP endpoint and a valid seat");
    auto& state = *_Impl;
    state.Endpoint = std::string(launch.Host) + ":" + std::to_string(launch.Port);
    state.Hello = Admission::Hello(Admission::HelloPrefix(launch.InstanceID, asset.Guid, asset.LocalID),
                                   runtime.GetProjectSettings().PhysicsBackend, launch.ClientIndex);
    if (state.Hello.empty()) return Failure(error, "Invalid physics backend for replication");
    if (!state.World.BeginClient(runtime, scene, asset.Guid, launch.ClientIndex, error)) return false;
    if (!state.Channel.ConnectDirect(launch.Host, launch.Port))
        return state.LinkFailure(error, state.Channel.LastError());
    // Resolve creates the adapter before loading the startup scene. Loading
    // assets must not consume the time allowed for a network round trip.
    state.Deadline = Clock::now() + JoinDeadline;
    return true;
}

void LocalReplicationClient::CancelInput() {
    _Impl->World.CancelInput();
}

void LocalReplicationClient::EnableLatencyMeasurement(bool enabled) noexcept {
    _Impl->Latency.Enable(enabled);
}

std::optional<double> LocalReplicationClient::RoundTripMilliseconds() const noexcept {
    return _Impl->Latency.Sample();
}

bool LocalReplicationClient::Receive(ClientHostStatus& status, std::string& error) {
    using Stage = Impl::Stage;
    auto& state = *_Impl;
    if (state.Ticking) return Failure(error, "Client replication tick already running");
    TickScope scope(state.Ticking);
    if (state.Current != Stage::Active && Clock::now() >= state.Deadline)
        return state.LinkFailure(error, state.Current == Stage::Connecting ? "connection timed out" :
            state.Current == Stage::Snapshot ? "initial replication snapshot timed out" : "admission timed out");
    if ((state.Current == Stage::Confirming || state.Current == Stage::Active) && !state.World.RefreshClient(error))
        return false;
    state.Channel.Pump();
    Event event;
    // One client link: leave the remainder in the link's bounded queue.
    // This also defers object changes sent after the last processed reply.
    unsigned replies = 0;
    while (replies < CallsPerTick && state.Channel.Poll(event)) {
        if (event.Type == EventType::Disconnected) {
            state.Latency.Enable(false);
            return state.LinkFailure(error, event.Error.empty() ? "connection closed" : event.Error);
        }
        if (event.Type == EventType::Connected) {
            if (state.Current != Stage::Connecting) return Failure(error, "Unexpected replication connection");
            if (!state.Channel.Send(event.Peer, BytesOf(state.Hello))) return state.LinkFailure(error, state.Channel.LastError());
            state.ControlQueued = true;
            state.Connection = event.Peer;
            state.Current = Stage::Snapshot;
            continue;
        }
        if (!state.Connection || event.Peer != state.Connection)
            return Failure(error, "Unexpected replication sender");
        if (state.Current == Stage::Snapshot && std::ranges::equal(event.Data, BytesOf(Admission::Mismatch)))
            return state.LinkFailure(error, "PHYSICS_BACKEND_MISMATCH: client and server require the same physics backend");
        if (state.Current == Stage::Confirming && std::ranges::equal(event.Data, BytesOf(Admission::Ready))) {
            state.Current = Stage::Active;
            continue;
        }
        if (const auto sequence = ProbeSequence(event.Data, Pong)) {
            if (state.Current != Stage::Active) return Failure(error, "Latency reply before admission");
            state.Latency.Receive(sequence);
            continue;
        }
        if (Session::IsPlayerFrame(event.Data)) {
            if (state.Current != Stage::Active) return Failure(error, "Player update before admission");
            if (!state.World.ApplyPlayerFrame(event.Data, error)) return false;
            continue;
        }
        if (Session::IsCommandStateFrame(event.Data)) {
            if (state.Current != Stage::Active) return Failure(error, "Command state before admission");
            if (!state.World.ApplyCommandStateFrame(event.Data, error)) return false;
            continue;
        }
        if (Session::IsEventFrame(event.Data)) {
            if (state.Current != Stage::Active) return Failure(error, "Event before admission");
            if (!state.World.ApplyEventFrame(event.Data, error)) return false;
            ++replies;
            continue;
        }
        if (Session::IsClockFrame(event.Data)) {
            if (state.Current != Stage::Active) return Failure(error, "Clock update before admission");
            if (!state.World.ApplyClockFrame(0, event.Data, error)) return false;
            continue;
        }
        if (Session::IsReplyFrame(event.Data)) {
            if (state.Current != Stage::Active) return Failure(error, "Request reply before admission");
            if (!state.World.ApplyReplyFrame(event.Data, error)) return false;
            ++replies;
            continue;
        }
        // Authority can revoke a baseline before its ACK arrives. Apply and
        // acknowledge the replacement while still waiting for admission.
        Bytes ack;
        if (!state.World.Apply(event.Data, ack, error)) return false;
        if (!ack.empty()) {
            if (!state.Channel.Send(state.Connection, ack)) return state.LinkFailure(error, state.Channel.LastError());
            state.ControlQueued = true;
        }
        if (state.Current == Stage::Snapshot) state.Current = Stage::Confirming;
    }
    status.State = state.Current == Stage::Active ? ClientHostState::Connected : ClientHostState::Connecting;
    return true;
}

bool LocalReplicationClient::Send(std::string& error) {
    auto& state = *_Impl;
    if (state.Ticking) return Failure(error, "Client replication tick already running");
    TickScope scope(state.Ticking);
    bool sending = std::exchange(state.ControlQueued, false);
    if (state.Current == Impl::Stage::Active) {
        Bytes frame;
        for (const auto build : {&Session::BuildInputFrame, &Session::BuildCommandFrame}) {
            frame.clear();
            if (!(state.World.*build)(frame, error)) return false;
            if (frame.empty()) continue;
            if (!state.Channel.Send(state.Connection, frame)) return state.LinkFailure(error, state.Channel.LastError());
            sending = true;
        }
        for (unsigned i = 0; i < CallsPerTick; ++i) {
            frame.clear();
            if (!state.World.BuildRequestFrame(frame, error)) return false;
            if (frame.empty()) break;
            if (!state.Channel.Send(state.Connection, frame)) return state.LinkFailure(error, state.Channel.LastError());
            sending = true;
        }
        frame.clear();
        if (!state.World.BuildClockFrame(0, frame, error)) return false;
        if (!frame.empty() && state.Channel.Send(state.Connection, frame)) sending = true;
        if (state.Latency.TrySend(state.Channel, state.Connection)) sending = true;
    }
    // Try writing now. A second dispatch here could invoke scripts between
    // simulation and presentation, so newly read messages wait for Receive.
    if (sending) state.Channel.Pump();
    return true;
}
}
