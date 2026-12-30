#include "LocalReplication.h"
#include "Admission.h"
#include "SceneTransfer.h"
#include "../Client/JoinResources.h"
#include "ReliableUdpLink.h"
#include "../../Tools/FrameTiming.h"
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
#include <set>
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
using Page = GameSproutFramework::SceneReceiveResult;
using Phase = GameSproutFramework::ScenePagePhase;
using Ticket = GameSproutFramework::PeerTicket;
constexpr unsigned CallsPerTick = 8; // per direction, per connection
constexpr unsigned MaxQueuedRequests = 32;
static_assert(Link::MaxFrameBytes >= GameSproutFramework::MaxReplicationFrameBytes);
static_assert(Link::MaxQueuedBytes >= GameSproutFramework::MaxReplicationFrameBytes +
              Admission::Ready.size() + Admission::TokenBytes);

// Keep ordered streams moving even when a peer sends only control messages.
// A legal large frame must make progress, so check bytes between messages.
struct ReceiveBudget {
    unsigned Frames = 0;
    std::size_t BytesRead = 0;
    bool Available() const { return Frames < 24 && BytesRead < 512 * 1024; }
    void Consume(const Bytes& frame) { ++Frames; BytesRead += frame.size(); }
};

// Reserve the worst-case size of the next custom message before polling.
// The wire envelope is included in our running byte count. Even two maximum
// payloads in succession fit the Framework dispatch budget.
struct MessageBudget {
    static constexpr auto MaxBytes = GameSproutFramework::MaxMessageDispatchBytes;
    static constexpr auto MaxPayload = GameSproutFramework::MaxMessagePayloadBytes;
    static_assert(MaxBytes >= MaxPayload && GameSproutFramework::MaxMessageDispatchCount > 0);
    unsigned Count = 0;
    std::size_t BytesRead = 0;
    bool Available() const {
        return Count < CallsPerTick && Count < GameSproutFramework::MaxMessageDispatchCount &&
               (Count < MaxBytes / MaxPayload || BytesRead <= MaxBytes - MaxPayload);
    }
    void Consume(const Bytes& frame) { ++Count; BytesRead += frame.size(); }
};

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
        // Record accepted samples once, not every frame that displays them.
        GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/hud_rtt_us",
            std::chrono::duration_cast<std::chrono::microseconds>(now - _Sent).count());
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

namespace {
// Custom messages do not compete for all of a peer's available send buffer.
// Peek, then commit only the messages accepted by the reliable link.
bool SendMessages(Session& world, Link& link, std::uint32_t peer, std::uint64_t seat,
                  bool& flush, std::string& error) {
    Bytes frame;
    MessageBudget budget;
    while (budget.Available()) {
        if (!world.BuildCustomFrame(seat, frame, error)) return false;
        if (frame.empty() || !link.CanQueueGameplay(peer, frame.size())) return true;
        if (!link.Send(peer, frame)) {
            if (link.LastError() == "send queue full") return true;
            return Failure(error, link.LastError());
        }
        if (!world.CommitCustomFrame(seat, frame, error)) return false;
        budget.Consume(frame);
        flush = true;
    }
    return true;
}

// Replacement evidence belongs to this instance. Keep a short, bounded
// history independent of both live transports and the player roster.
struct ReplacementHistory {
    using Key = std::pair<std::uint64_t, std::uint64_t>;
    std::set<Key> Retired;
    std::deque<std::pair<Key, Clock::time_point>> Expiry;

    void Trim() {
        const auto now = Clock::now();
        while (!Expiry.empty() && (Expiry.front().second <= now || Expiry.size() > 65536)) {
            Retired.erase(Expiry.front().first);
            Expiry.pop_front();
        }
    }
    void Record(Admission::Login login) {
        Key key{login.PlayerId, login.Attempt};
        if (Retired.insert(key).second)
            Expiry.emplace_back(key, Clock::now() + std::chrono::minutes(2));
        Trim();
    }
    bool Contains(Admission::Login login) const {
        return Retired.contains({login.PlayerId, login.Attempt});
    }
};
} // namespace

struct LocalReplicationServer::Impl {
    struct Connection {
        Ticket Binding;
        Admission::Login Login;
        Clock::time_point ReplyExpiry{};
        bool Rejected = false;
        bool WaitingForAck = false;
        bool Admitted = false;
        std::optional<Admission::Token> AwaitingScene;
        std::uint64_t PendingPong = 0;
        std::deque<Bytes> Inbound;
        std::size_t PendingBytes = 0;
        unsigned PendingRequests = 0;

        bool AtHighWater() const {
            // Leave headroom for any legal frame between two polls.
            return Inbound.size() >= Link::MaxQueuedFrames / 2 ||
                   PendingBytes >= Link::MaxQueuedBytes - Link::MaxFrameBytes;
        }

        bool Queue(Bytes& bytes) {
            if (Inbound.size() >= Link::MaxQueuedFrames || bytes.size() > Link::MaxQueuedBytes - PendingBytes)
                return false;
            if (Session::IsRequestFrame(bytes) && ++PendingRequests > MaxQueuedRequests) return false;
            PendingBytes += bytes.size();
            Inbound.push_back(std::move(bytes));
            return true;
        }

    };
    Link Channel;
    Session World;
    bool Ticking = false;
    bool AdmissionQueued = false;
    std::string Prefix;
    PhysicsBackend Backend{};
    std::uint32_t SimulationHz = 0;
    std::map<std::uint32_t, Connection> Connections;

    std::map<std::uint64_t, std::uint32_t> ByPlayer;
    std::set<std::uint64_t> FreeSeats;
    std::uint64_t LastSeat = 0;
    ReplacementHistory History;

    void Drop(std::uint32_t id) {
        const auto record = Connections.find(id);
        if (record == Connections.end()) return;
        const auto ticket = record->second.Binding;
        Connections.erase(record);
        Channel.Disconnect(id);
        if (!ticket.Seat) return;
        const auto current = ByPlayer.find(ticket.PlayerId);
        if (current == ByPlayer.end() || current->second != id) return;
        ByPlayer.erase(current);
        FreeSeats.insert(ticket.Seat);
        std::string detail;
        if (World.IsCurrentPeer(ticket)) World.RemovePeer(ticket, detail);
    }

    bool ReplyAndWait(std::uint32_t id, Connection& connection, std::string_view text) {
        if (!Channel.Send(id, BytesOf(text))) return false;
        AdmissionQueued = true;
        connection.Rejected = true;
        connection.ReplyExpiry = Clock::now() + std::chrono::seconds(5);
        return true;
    }

    // Called in transport arrival order, before traversing the map of peers.
    // Replacing any other record is safe here, including one later in map order.
    bool Login(std::uint32_t id, Connection& connection, const Bytes& bytes) {
        if (connection.Rejected || bytes.empty()) return false;
        const std::string_view hello(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (const auto query = Admission::ReadQuery(Prefix, hello)) {
            if (!History.Contains(*query)) return false;
            return ReplyAndWait(id, connection, std::string(Admission::Replaced) + Admission::Format(*query));
        }
        const auto request = Admission::ParseHello(Prefix, hello);
        if (!request) return false;
        if (request->Backend != Backend) return ReplyAndWait(id, connection, Admission::Mismatch);
        if (request->SimulationHz != SimulationHz) return ReplyAndWait(id, connection, Admission::RateMismatch);
        const auto login = request->Identity;
        const auto old = ByPlayer.find(login.PlayerId);
        const auto previous = old == ByPlayer.end() ? Connections.end() : Connections.find(old->second);
        const bool replacing = previous != Connections.end();
        if (History.Contains(login) || (replacing && previous->second.Login == login))
            return ReplyAndWait(id, connection, Admission::Rejected);
        const auto seat = replacing ? previous->second.Binding.Seat :
                          FreeSeats.empty() ? LastSeat + 1 : *FreeSeats.begin();
        Ticket ticket;
        std::string detail;
        if (!seat || !World.AddPeer(seat, login.PlayerId, ticket, detail)) return false;
        if (replacing) {
            const auto former = previous->first;
            const auto prior = previous->second.Login;
            Channel.Disconnect(former);
            Connections.erase(previous);
            History.Record(prior);
        } else if (FreeSeats.empty()) {
            LastSeat = seat;
        } else {
            FreeSeats.erase(FreeSeats.begin());
        }
        ByPlayer[login.PlayerId] = id;
        connection.Binding = ticket;
        connection.Login = login;
        AdmissionQueued = true;
        return Channel.Send(id, BytesOf(Admission::Assign(login, seat)));
    }

    bool Receive(std::uint32_t id, Connection& connection, const Bytes& bytes) {
        std::string detail;
        if (!World.IsCurrentPeer(connection.Binding)) return false;
        if (const auto ready = Admission::ReadControl(bytes, Admission::ClientSceneReady)) {
            if (connection.AwaitingScene != ready || !World.ResumePeer(connection.Binding.Seat, *ready, detail))
                return false;
            connection.AwaitingScene.reset();
            return true;
        }
        if (const auto sequence = ProbeSequence(bytes, Ping)) {
            if (!connection.Admitted) return false;
            connection.PendingPong = sequence;
            return true;
        }
        if (Session::IsInputFrame(bytes))
            return connection.Admitted && World.ApplyInputFrame(connection.Binding.Seat, bytes, detail);
        if (Session::IsCommandFrame(bytes))
            return connection.Admitted && World.ApplyCommandFrame(connection.Binding.Seat, bytes, detail);
        if (Session::IsClockFrame(bytes))
            return connection.Admitted && World.ApplyClockFrame(connection.Binding.Seat, bytes, detail);
        if (Session::IsCustomFrame(bytes))
            return connection.Admitted && World.RosterReady(connection.Binding.Seat) &&
                   World.ApplyCustomFrame(connection.Binding.Seat, bytes, detail);
        if (Session::IsRequestFrame(bytes))
            return connection.Admitted && World.ApplyRequestFrame(connection.Binding.Seat, bytes, detail);

        Page page;
        if (!World.AckScene(connection.Binding.Seat, bytes, page, detail)) return false;
        connection.WaitingForAck = World.HasPendingFrame(connection.Binding.Seat);
        if (page.Duplicate || !page.Complete) return true;
        if (connection.Admitted || connection.AwaitingScene) return false;
        if (page.Phase == Phase::Initial) {
            // Keep receiving stage controls. The sender stops building pages
            // while the client is paused, but other peers keep their budgets.
            connection.AwaitingScene = page.Token;
            if (!Channel.Send(id, Admission::Control(Admission::Complete, page.Token))) return false;
        } else {
            if (page.Phase != Phase::CatchUp || !World.AdmitPeer(connection.Binding, detail)) return false;
            if (!Channel.Send(id, Admission::Control(Admission::Ready, page.Token))) return false;
            if (!World.CommitPeer(connection.Binding, detail)) return false;
            connection.Admitted = true;
        }
        AdmissionQueued = true;
        return true;
    }

    bool Dispatch(std::uint32_t id, Connection& connection) {
        unsigned calls = 0;
        ReceiveBudget budget;
        MessageBudget messages;
        while (budget.Available() && !connection.Inbound.empty()) {
            const auto& frame = connection.Inbound.front();
            if (Session::IsCustomFrame(frame)) {
                if (!messages.Available()) break;
                messages.Consume(frame);
            } else if (Session::IsRequestFrame(frame)) {
                if (calls == CallsPerTick) break;
                ++calls;
                --connection.PendingRequests;
            }
            if (!Receive(id, connection, frame)) return false;
            budget.Consume(frame);
            connection.PendingBytes -= frame.size();
            connection.Inbound.pop_front();
        }
        if (Channel.IsPaused(id) && connection.PendingBytes < Link::MaxQueuedBytes / 4 &&
            connection.Inbound.size() < Link::MaxQueuedFrames / 4 && !Channel.Resume(id)) return false;
        if (!connection.Admitted) return true;
        std::string detail;
        return World.IsCurrentPeer(connection.Binding) && World.DispatchMessages(connection.Binding.Seat, detail);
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
    state.SimulationHz = runtime.GetProjectSettings().SimulationHz;
    const bool listening = directIPv4.empty() ? state.Channel.Listen(launch.Port)
                                             : state.Channel.ListenDirect(directIPv4, launch.Port);
    if (!listening)
        return {ServerHostState::Failed, 0, "bind", "REPLICATION_BIND_FAILED"};
    std::string detail;
    if (!state.World.BeginServer(runtime, scene, asset.Guid, detail))
        return {ServerHostState::Failed, 0, "init", "REPLICATION_START_FAILED"};
    return {ServerHostState::Starting};
}

bool LocalReplicationServer::Receive(ServerHostPhase phase, std::string& error) {
    GAMESPROUT_CSV_FRAME_SCOPE(Player, "server/net/receive");
    auto& state = *_Impl;
    if (state.Ticking) return Failure(error, "Server replication tick already running");
    TickScope scope(state.Ticking);
    if (phase != ServerHostPhase::Serving) return true;
    state.Channel.Pump();
    if (!state.Channel.Port()) return Failure(error, "REPLICATION_LISTENER_FAILED");
    Event event;
    // Poll can restore buffered receive data as credit becomes available.
    // Keep one bounded batch per tick even with continuously active senders.
    state.History.Trim();
    std::size_t events = 0, bytes = 0;
    while (events < Link::MaxPendingEvents && bytes < Link::MaxPendingBytes && state.Channel.Poll(event)) {
        ++events;
        bytes += event.Data.size();
        if (event.Type == EventType::Connected) {
            state.Connections.try_emplace(event.Peer);
        } else if (event.Type == EventType::Disconnected) {
            state.Drop(event.Peer);
        } else {
            const auto peer = state.Connections.find(event.Peer);
            if (peer == state.Connections.end()) continue;
            auto& connection = peer->second;
            if (!connection.Binding.Seat) {
                if (!state.Login(event.Peer, connection, event.Data)) state.Drop(event.Peer);
            } else if (!connection.Queue(event.Data) ||
                       (connection.AtHighWater() && !state.Channel.Pause(event.Peer))) {
                state.Drop(event.Peer);
            }
        }
    }
    // A burst defers only its own connection. Preserve stream order across
    // requests, inputs and ACKs, then capture outcomes for all recipients.
    for (auto it = state.Connections.begin(); it != state.Connections.end();) {
        auto& [id, connection] = *it++;
        if (connection.Rejected) {
            if (Clock::now() >= connection.ReplyExpiry) state.Drop(id);
        } else if (!state.Dispatch(id, connection)) state.Drop(id);
    }
    return true;
}

bool LocalReplicationServer::Send(ServerHostPhase phase, ServerHostStatus& status, std::string& error) {
    GAMESPROUT_CSV_FRAME_SCOPE(Player, "server/net/send");
    auto& state = *_Impl;
    if (state.Ticking) return Failure(error, "Server replication tick already running");
    TickScope scope(state.Ticking);
    status.Players = 0;
    if (phase == ServerHostPhase::Draining) {
        state.Channel.Close();
        const bool drained = state.World.DrainPeers(error);
        state.World.Reset();
        state.ByPlayer.clear();
        state.History = {};
        state.FreeSeats.clear();
        state.LastSeat = 0;
        state.Connections.clear();
        state.AdmissionQueued = false;
        status.State = ServerHostState::Drained;
        return drained;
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
    Bytes frame;
    bool flush = std::exchange(state.AdmissionQueued, false);
    for (auto it = state.Connections.begin(); it != state.Connections.end();) {
        auto& [id, connection] = *it++;
        // RefreshServer may retire the outstanding batch after a visibility
        // change. A superseded ACK must neither stall nor admit this peer.
        if (connection.WaitingForAck) connection.WaitingForAck = state.World.HasPendingFrame(connection.Binding.Seat);
        if (connection.AwaitingScene) continue;
        // Never enqueue the same snapshot twice. A stalled peer holds one
        // bounded frame and cannot impede the other peers' baselines.
        if (connection.Binding.Seat && !connection.WaitingForAck) {
            frame.clear();
            if (!state.World.Build(connection.Binding.Seat, frame, error)) return false;
            if (!frame.empty()) {
                Page page;
                if (!state.World.PendingScenePage(connection.Binding.Seat, page))
                    return Failure(error, "Missing pending scene page after replication build");
                if ((page.Started && !state.Channel.Send(id, Admission::Control(Admission::Start, page.Token))) ||
                    !state.Channel.SendOwned(id, std::move(frame))) {
                    state.Drop(id);
                    continue;
                }
                connection.WaitingForAck = true;
                flush = true;
            }
        }
        // A pending world ACK does not stall player updates or replies.
        if (connection.Admitted) {
            // Publish the roster and control generation before the matching
            // command result and one-shot effects. Do not skip an earlier
            // rejected enqueue and continue with a later gameplay frame.
            const auto seat = connection.Binding.Seat;
            bool sent = true;
            for (unsigned page = 0; page < CallsPerTick; ++page) {
                frame.clear();
                if (!state.World.BuildPlayerFrame(seat, frame, error)) return false;
                if (frame.empty()) break;
                sent = state.Channel.Send(id, frame);
                if (!sent) break;
                flush = true;
                if (!state.World.HasPlayerPages(seat)) break;
            }
            if (sent && (!state.World.RosterReady(seat) || state.World.HasPlayerPages(seat))) {
                ++status.Players;
                continue;
            }
            if (sent) {
                frame.clear();
                if (!state.World.BuildCommandStateFrame(seat, frame, error)) return false;
                if (!frame.empty()) {
                    sent = state.Channel.Send(id, frame);
                    if (sent) flush = true;
                }
            }
            for (const auto build : {&Session::BuildEventFrame, &Session::BuildReplyFrame}) {
                for (unsigned i = 0; sent && i < CallsPerTick; ++i) {
                    frame.clear();
                    if (!(state.World.*build)(connection.Binding.Seat, frame, error)) return false;
                    if (frame.empty()) break;
                    sent = state.Channel.Send(id, frame);
                    if (sent) flush = true;
                }
            }
            std::string messageError;
            if (!sent || !SendMessages(state.World, state.Channel, id, seat, flush, messageError)) {
                state.Drop(id);
                continue;
            }
            // Time samples and HUD diagnostics use this same ordered link
            // after all gameplay traffic. A full queue may skip a sample.
            frame.clear();
            if (!state.World.BuildClockFrame(connection.Binding.Seat, frame, error)) return false;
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
    std::string Hello, Prefix, SceneGuid, Host;
    std::uint64_t SceneId = 0;
    std::uint16_t Port = 0;
    Admission::Login Login;
    Clock::time_point ProbeDeadline{};
    bool Lost = false;
    bool Identified = false;
    std::string OriginalError;
    IGRuntime* Runtime = nullptr;
    PhysicsBackend Backend{};
    std::uint32_t SimulationHz = 0;
    IJoinResources* Resources = nullptr;
    std::uint64_t ResourceProgress = 0;
    Page Received;
    std::optional<Admission::Token> ExpectedStart;
    Bytes DeferredAck;
    std::uint64_t JoinProgress = 0;
    std::uint32_t Connection = 0;
    enum class Stage { Connecting, Assigning, Snapshot, CatchUp, Active, Checking, Replaced, Failed } Current = Stage::Connecting;
    enum class Work { None, Loading, Assembling, Execution } Pending = Work::None;

    bool LinkFailure(std::string& error, std::string_view reason) const {
        error = "Game UDP " + Endpoint + ": ";
        error.append(reason);
        return false;
    }

    bool Connected() const noexcept {
        // RosterReady also checks that the current scene page has been applied.
        // A pending live resource load must not undo an earlier admission.
        return Current == Stage::Active && Identified;
    }

    bool Terminal(const Event& event, std::string& error) {
        Lost = Connection && event.Peer == Connection;
        return LinkFailure(error, event.Error.empty() ? "connection closed" : event.Error);
    }

    // A client has exactly one transport. Losing its port retires that peer
    // immediately, but Poll can still return buffered pages before its terminal.
    // Discard those pages instead of acknowledging them on a dead connection.
    // Only a matching Disconnected event permits an independent status inquiry.
    bool TransportAlive(std::string& error) {
        if (!Connection || Channel.Port()) return true;
        Event event;
        while (Channel.Poll(event))
            if (event.Type == EventType::Disconnected && event.Peer == Connection) return Terminal(event, error);
        return LinkFailure(error, "connection closed without a terminal event");
    }

    void Stop() noexcept {
        if (Current == Stage::Failed) return;
        Current = Stage::Failed;
        Pending = Work::None;
        if (auto* loader = std::exchange(Resources, nullptr)) loader->Cancel();
        Latency.Enable(false);
        Channel.Close();
        World.Reset();
        DeferredAck.clear();
    }

    // Close and discard the old world before opening a short, independent
    // inquiry. No login, application callback or implicit reconnect occurs.
    bool CheckDisconnect(std::string& error) {
        if (!Lost) TransportAlive(error); // An allocation failure in Resume can retire the peer.
        Stop();
        if (!Lost || !Connection || !Channel.ConnectDirect(Host, Port)) return false;
        OriginalError = std::exchange(error, {});
        Current = Stage::Checking;
        Connection = 0;
        ProbeDeadline = Clock::now() + std::chrono::seconds(2);
        return true;
    }

    bool PollReason(std::string& error) {
        Channel.Pump();
        Event event;
        while (Clock::now() < ProbeDeadline) {
            if (!Channel.Poll(event)) return true;
            if (event.Type == EventType::Connected && !Connection) {
                Connection = event.Peer;
                if (!Channel.Send(Connection, BytesOf(Admission::Query(Prefix, Login)))) break;
                Channel.Pump();
                continue;
            }
            if (event.Type == EventType::Frame && event.Peer == Connection &&
                std::ranges::equal(event.Data, BytesOf(std::string(Admission::Replaced) + Admission::Format(Login)))) {
                Channel.Close();
                Current = Stage::Replaced;
                return true;
            }
            break;
        }
        Stop();
        error = std::move(OriginalError);
        return false;
    }

    bool Progress(std::string& error, bool roster = false) {
        if (Current == Stage::Active && !roster) return true;
        if (!++JoinProgress) return Failure(error, "Replication join progress exhausted");
        return true;
    }

    bool Queue(std::span<const std::uint8_t> data, std::string& error) {
        if (!Channel.Send(Connection, data)) return LinkFailure(error, Channel.LastError());
        ControlQueued = true;
        return true;
    }

    bool Resume(std::string& error) {
        if (!Channel.Resume(Connection)) return LinkFailure(error, Channel.LastError());
        return true;
    }

    bool Prepare(std::string& error) {
        if (Current != Stage::Active && !Channel.Pause(Connection))
            return LinkFailure(error, Channel.LastError());
        std::vector<ResourceReference> roots;
        if (!World.TakeSceneResources(Received.Token, roots, error)) return false;
        // The initial load also installs project settings, even for an empty tree.
        if (!roots.empty() || Current == Stage::Snapshot) {
            if (!Resources->Begin(roots, error)) {
                error = "Cannot begin scene resource preparation: " + error;
                return false;
            }
            ResourceProgress = Resources->Progress();
            Pending = Work::Loading;
        } else {
            Pending = Work::Assembling;
        }
        return true;
    }

    bool AdvancePreparation(std::string& error) {
        if (Pending == Work::Loading) {
            GAMESPROUT_CSV_FRAME_SCOPE(Player, "player/net/resource_poll");
            bool done = false;
            if (!Resources->Poll(done, error)) {
                error = "Scene resource preparation failed: " + error;
                return false;
            }
            const auto progress = Resources->Progress();
            if (progress != ResourceProgress) {
                ResourceProgress = progress;
                if (!Progress(error)) return false;
            }
            if (!done) return true;
            if (Current == Stage::Snapshot) {
                const auto& applied = Runtime->GetProjectSettings();
                if (applied.PhysicsBackend != Backend)
                    return Failure(error, "Applied physics backend does not match the scene handshake");
                if (applied.SimulationHz != SimulationHz)
                    return Failure(error, "SIMULATION_HZ_MISMATCH: applied SimulationHz differs from the scene handshake");
            }
            Pending = Work::Assembling;
        }
        if (Pending != Work::Assembling) return true;
        bool finished = false;
        {
            GAMESPROUT_CSV_FRAME_SCOPE(Player, "player/net/assemble");
            if (!World.ApplyReceivedScene(Received.Token, finished, error)) {
                error = "Scene assembly failed: " + error;
                return false;
            }
        }
        if (!Progress(error)) return false;
        if (!finished) return true;
        if (Current == Stage::Snapshot) {
            Pending = Work::Execution;
            return true;
        }
        Pending = Work::None;
        if (Channel.IsPaused(Connection) && !Resume(error)) return false;
        if (!Queue(DeferredAck, error)) return false;
        DeferredAck.clear();
        return true;
    }

    bool SceneFrame(const Bytes& bytes, std::string& error) {
        if (const auto token = Admission::ReadControl(bytes, Admission::Start)) {
            const auto& prior = Received.Token;
            if (Current != Stage::Snapshot || ExpectedStart || token->Sequence != 1 ||
                (prior.World && (token->World != prior.World || token->Connection != prior.Connection ||
                                 token->Epoch <= prior.Epoch)))
                return Failure(error, "Stale or unexpected scene Start");
            ExpectedStart = token;
            return true;
        }
        if (const auto token = Admission::ReadControl(bytes, Admission::Complete)) {
            if (Current != Stage::Snapshot || ExpectedStart || !Received.Complete || Received.Token != *token)
                return Failure(error, "Stale or unexpected scene Complete");
            return Prepare(error);
        }
        if (const auto token = Admission::ReadControl(bytes, Admission::Ready)) {
            if (Current != Stage::CatchUp || Received.Phase != Phase::CatchUp ||
                !Received.Complete || Received.Token != *token)
                return Failure(error, "Admission before catch-up or for a stale scene");
            Current = Stage::Active;
            return true;
        }

        Bytes ack;
        Page page;
        if (!World.ReceiveScene(bytes, ack, page, error)) return false;
        if (ack.empty()) return Failure(error, "Scene page has no acknowledgement");
        if (page.Duplicate) return Queue(ack, error);
        const auto phase = Current == Stage::Snapshot ? Phase::Initial :
                           Current == Stage::CatchUp ? Phase::CatchUp : Phase::Live;
        if (page.Phase != phase || page.Started != ExpectedStart.has_value() ||
            (ExpectedStart && *ExpectedStart != page.Token))
            return Failure(error, "Scene page does not match host stage or Start token");
        ExpectedStart.reset();
        Received = page;
        if (!Progress(error)) return false;
        if (phase == Phase::Initial) {
            GAMESPROUT_CSV_FRAME_COUNT(Player, "player/join/initial_bytes", bytes.size());
            return Queue(ack, error);
        }
        if (phase == Phase::CatchUp) {
            GAMESPROUT_CSV_FRAME_COUNT(Player, "player/join/catch_up_bytes", bytes.size());
        }
        DeferredAck = std::move(ack);
        return Prepare(error);
    }

    bool Dispatch(std::string& error);
};

LocalReplicationClient::LocalReplicationClient() : _Impl(std::make_unique<Impl>()) {}
LocalReplicationClient::~LocalReplicationClient() { _Impl->Stop(); }

bool LocalReplicationClient::Start(IGRuntime& runtime, IScene& scene, const ResourceReference& asset,
                                    const ClientHostLaunch& launch, PhysicsBackend backend, std::uint32_t simulationHz,
                                    Admission::Login login, IJoinResources* resources, std::string& error) {
    if (launch.Transport != "udp" || !IsGameIPv4(launch.Host) || !launch.Port || launch.InstanceID.empty() ||
        !launch.ClientIndex)
        return Failure(error, "Framework replication requires an IPv4 reliable UDP endpoint and a client index");
    if (!login) return Failure(error, "Framework replication requires --player-id and --login-attempt");
    if (!Admission::ValidSimulationHz(simulationHz)) return Failure(error, "Invalid SimulationHz for replication");
    auto& state = *_Impl;
    if (!resources || state.Resources || state.Current != Impl::Stage::Connecting)
        return Failure(error, "Replication requires a fresh scene resource session");
    if (runtime.IsScriptExecutionEnabled() || runtime.IsExecuting())
        return Failure(error, "Scene reception requires an idle Runtime before execution");
    state.Endpoint = std::string(launch.Host) + ":" + std::to_string(launch.Port);
    state.Prefix = Admission::HelloPrefix(launch.InstanceID, asset.Guid, asset.LocalID);
    state.Login = login;
    state.Host = launch.Host;
    state.Port = launch.Port;
    state.SceneId = scene.GetInstanceID();
    state.SceneGuid = asset.Guid;
    state.Hello = Admission::Hello(state.Prefix, backend, simulationHz, login);
    if (state.Hello.empty()) return Failure(error, "Invalid physics backend for replication");
    if (!state.Channel.ConnectDirect(launch.Host, launch.Port))
        return state.LinkFailure(error, state.Channel.LastError());
    state.Runtime = &runtime;
    state.Backend = backend;
    state.SimulationHz = simulationHz;
    state.Resources = resources;
    return true;
}

bool LocalReplicationClient::CheckingReplacement() const noexcept {
    return _Impl->Current == Impl::Stage::Checking;
}

bool LocalReplicationClient::Replaced() const noexcept {
    return _Impl->Current == Impl::Stage::Replaced;
}

std::uint64_t LocalReplicationClient::JoinProgress() const noexcept {
    return _Impl->JoinProgress;
}

bool LocalReplicationClient::NeedsExecution() const noexcept {
    return _Impl->Pending == Impl::Work::Execution;
}

bool LocalReplicationClient::ExecutionStarted(std::string& error) {
    auto& state = *_Impl;
    if (state.Ticking || !NeedsExecution()) return Failure(error, "Unexpected client execution acknowledgement");
    TickScope scope(state.Ticking);
    if (!state.Runtime->IsScriptExecutionEnabled() || state.Runtime->IsExecuting())
        return Failure(error, "Client execution must start before resuming scene transfer");
    if (!state.World.RefreshClient(error) || !state.Resume(error) ||
        !state.Queue(Admission::Control(Admission::ClientSceneReady, state.Received.Token), error) ||
        !state.Progress(error)) return state.CheckDisconnect(error);
    state.Pending = Impl::Work::None;
    state.Current = Impl::Stage::CatchUp;
    return true;
}

bool LocalReplicationClient::HasControl() const noexcept {
    return _Impl->Connected() && _Impl->World.ControlledObject() != 0;
}

double LocalReplicationClient::ClientPredictionRate() {
    return _Impl->Connected() ? _Impl->World.ClientPredictionRate() : 1.0;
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
    auto& state = *_Impl;
    if (state.Ticking) return Failure(error, "Client replication tick already running");
    TickScope scope(state.Ticking);
    GAMESPROUT_CSV_FRAME_SCOPE(Player, "player/net/receive");
    if (CheckingReplacement()) return state.PollReason(error);
    if (!state.Resources) return Failure(error, "Replication client is not running");
    if (!state.Dispatch(error)) return state.CheckDisconnect(error);
    if (state.Connected() && state.Pending == Impl::Work::None &&
        !state.World.DispatchMessages(0, error)) {
        state.Stop();
        return false;
    }
    // A live delta whose dependencies are already resident can be committed
    // without pausing the link. Otherwise preserve the following frame order.
    if (state.Pending != Impl::Work::None && !state.Channel.IsPaused(state.Connection) &&
        !state.Channel.Pause(state.Connection)) {
        state.LinkFailure(error, state.Channel.LastError());
        return state.CheckDisconnect(error);
    }
    status.State = state.Connected() ? ClientHostState::Connected : ClientHostState::Connecting;
    return true;
}

bool LocalReplicationClient::Impl::Dispatch(std::string& error) {
    GAMESPROUT_CSV_FRAME_SCOPE(Player, "player/net/dispatch");
    if (Pending == Work::None && (Current == Stage::CatchUp || Current == Stage::Active) &&
        !World.RefreshClient(error)) return false;
    {
        GAMESPROUT_CSV_FRAME_SCOPE(Player, "player/net/pump_receive");
        Channel.Pump();
    }
    if (!TransportAlive(error)) return false;
    // An earlier blocked slice may have queued script messages. Finish it
    // and dispatch those messages before polling the resumed link again.
    if (Pending != Work::None) return AdvancePreparation(error);
    Event event;
    // One client link: leave the remainder in the link's bounded queue.
    // This also defers object changes sent after the last processed reply.
    unsigned events = 0, replies = 0;
    ReceiveBudget budget;
    MessageBudget messages;
    while (budget.Available() && messages.Available() && events + replies < CallsPerTick && Channel.Poll(event)) {
        budget.Consume(event.Data);
        if (event.Type == EventType::Disconnected) return Terminal(event, error);
        if (!TransportAlive(error)) return false;
        if (event.Type == EventType::Connected) {
            if (Current != Stage::Connecting) return Failure(error, "Unexpected replication connection");
            Connection = event.Peer;
            if (!Queue(BytesOf(Hello), error)) return false;
            Current = Stage::Assigning;
            continue;
        }
        if (!Connection || event.Peer != Connection)
            return Failure(error, "Unexpected replication sender");
        if (Current == Stage::Assigning) {
            if (std::ranges::equal(event.Data, BytesOf(Admission::Mismatch)))
                return LinkFailure(error, "PHYSICS_BACKEND_MISMATCH: client and server require the same physics backend");
            if (std::ranges::equal(event.Data, BytesOf(Admission::RateMismatch)))
                return LinkFailure(error, "SIMULATION_HZ_MISMATCH: client and server require the same SimulationHz");
            if (std::ranges::equal(event.Data, BytesOf(Admission::Rejected)))
                return LinkFailure(error, "LOGIN_REJECTED: attempt already used");
            const auto seat = event.Data.empty() ? 0 : Admission::ReadSeat(
                {reinterpret_cast<const char*>(event.Data.data()), event.Data.size()}, Login);
            auto* root = Runtime->QueryGameObject(SceneId);
            auto* scene = root ? root->GetScene() : nullptr;
            if (!seat || !scene || scene->GetInstanceID() != SceneId)
                return Failure(error, "Missing or stale login assignment");
            if (!World.BeginClient(*Runtime, *scene, SceneGuid, seat, Login.PlayerId, error)) return false;
            Current = Stage::Snapshot;
            continue;
        }
        if (const auto sequence = ProbeSequence(event.Data, Pong)) {
            if (Current != Stage::Active) return Failure(error, "Latency reply before admission");
            Latency.Receive(sequence);
            continue;
        }
        if (Session::IsPlayerFrame(event.Data)) {
            if (Current != Stage::Active) return Failure(error, "Player update before admission");
            bool advanced = false;
            if (!World.ApplyPlayerFrame(event.Data, error, &advanced)) return false;
            if (!Identified && advanced && !Progress(error, true)) return false;
            if (World.RosterReady()) {
                if (World.LocalPlayerId() != Login.PlayerId)
                    return Failure(error, "Local player identity does not match login");
                Identified = true;
            }
            continue;
        }
        if (Session::IsCustomFrame(event.Data)) {
            if (Current != Stage::Active || !World.RosterReady())
                return Failure(error, "Custom message before local player admission");
            if (!World.ApplyCustomFrame(0, event.Data, error)) return false;
            messages.Consume(event.Data);
            continue;
        }
        if (Session::IsCommandStateFrame(event.Data)) {
            if (Current != Stage::Active) return Failure(error, "Command state before admission");
            if (!World.ApplyCommandStateFrame(event.Data, error)) return false;
            continue;
        }
        if (Session::IsEventFrame(event.Data)) {
            if (Current != Stage::Active) return Failure(error, "Event before admission");
            if (!World.ApplyEventFrame(event.Data, error)) return false;
            ++events;
            continue;
        }
        if (Session::IsClockFrame(event.Data)) {
            if (Current != Stage::Active) return Failure(error, "Clock update before admission");
            if (!World.ApplyClockFrame(0, event.Data, error)) return false;
            continue;
        }
        if (Session::IsReplyFrame(event.Data)) {
            if (Current != Stage::Active) return Failure(error, "Request reply before admission");
            if (!World.ApplyReplyFrame(event.Data, error)) return false;
            ++replies;
            continue;
        }
        const auto before = JoinProgress;
        if (!SceneFrame(event.Data, error)) return false;
        if (Pending != Work::None) {
            if (Current == Stage::Active) {
                GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/live_page", 1);
            }
            // An already resident Live page can commit now. Keep the outer
            // tick guard and the same byte, message and callback budgets.
            if (!AdvancePreparation(error)) return false;
            if (Current == Stage::Active && Pending == Work::None) {
                if (!messages.Count) continue;
                // Custom messages dispatch once, at the end of Receive.
                // An event or reply after the page must not overtake them.
                GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/script_stop", 1);
                break;
            }
        }
        if (Pending != Work::None || before != JoinProgress) {
            GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/page_stop", 1);
            break;
        }
    }
    GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/frames", budget.Frames);
    GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/bytes", budget.BytesRead);
    GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/events", events);
    GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/replies", replies);
    GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/custom", messages.Count);
    GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/custom_bytes", messages.BytesRead);
    if (!budget.Available() || !messages.Available() || events + replies >= CallsPerTick) {
        GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/budget_stop", 1);
        if (!budget.Available()) {
            GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/budget_transport", 1);
        }
        if (!messages.Available()) {
            const bool full = messages.Count >= CallsPerTick ||
                              messages.Count >= GameSproutFramework::MaxMessageDispatchCount;
            GAMESPROUT_CSV_FRAME_COUNT(Player, full ? "player/net/budget_custom" : "player/net/budget_reserve", 1);
        }
        if (events + replies >= CallsPerTick) {
            GAMESPROUT_CSV_FRAME_COUNT(Player, "player/net/budget_callbacks", 1);
        }
    }
    return true;
}

bool LocalReplicationClient::Send(std::string& error) {
    auto& state = *_Impl;
    if (state.Ticking) return Failure(error, "Client replication tick already running");
    TickScope scope(state.Ticking);
    GAMESPROUT_CSV_FRAME_SCOPE(Player, "player/net/send");
    if (CheckingReplacement() || Replaced()) return true;
    if (!state.Resources) return Failure(error, "Replication client is not running");
    if (!state.TransportAlive(error)) return state.CheckDisconnect(error);
    // The transport pause gates receive callbacks only. Gameplay cannot be
    // submitted during local preparation or before the server grants admission.
    if (state.Pending != Impl::Work::None) return true;
    bool sending = std::exchange(state.ControlQueued, false);
    if (state.Connected()) {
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
        if (!SendMessages(state.World, state.Channel, state.Connection, 0, sending, error)) return false;
        frame.clear();
        if (!state.World.BuildClockFrame(0, frame, error)) return false;
        if (!frame.empty() && state.Channel.Send(state.Connection, frame)) sending = true;
        if (state.Latency.TrySend(state.Channel, state.Connection)) sending = true;
    }
    // Try writing now. A second dispatch here could invoke scripts between
    // simulation and presentation, so newly read messages wait for Receive.
    if (sending) {
        GAMESPROUT_CSV_FRAME_SCOPE(Player, "player/net/pump_send");
        state.Channel.Pump();
        if (!state.TransportAlive(error)) return state.CheckDisconnect(error);
    }
    return true;
}
}
