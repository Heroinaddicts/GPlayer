#include "ReliableUdpLink.h"
#include <Foundation/StandaloneNet.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <deque>
#include <list>
#include <map>
#include <new>
#include <utility>

namespace GPlayer {
namespace {
using Bytes = std::vector<std::uint8_t>;
using EventType = ReliableUdpEventType;
constexpr std::size_t MessageLimit = 65536;
constexpr std::size_t HeaderBytes = 8;
constexpr std::size_t FragmentBytes = MessageLimit - HeaderBytes;

// Only a numeric unicast address may reach the active launch API. In
// particular, do not fall back to a synchronous hostname lookup.
bool Unicast(std::string_view address) {
    for (unsigned i = 0; i != 4; ++i) {
        const auto dot = address.find('.');
        if ((dot == address.npos) != (i == 3)) return false;
        const auto field = address.substr(0, dot);
        if (field.empty() || field.size() > 3 || (field.size() > 1 && field.front() == '0')) return false;
        unsigned octet = 0;
        const auto end = field.data() + field.size();
        const auto parsed = std::from_chars(field.data(), end, octet);
        if (parsed.ec != std::errc{} || parsed.ptr != end || octet > 255) return false;
        if (!i && (octet == 0 || octet >= 224)) return false;
        if (i == 3) return octet != 255;
        address.remove_prefix(dot + 1);
    }
    return false;
}

// Foundation already orders and deduplicates whole messages. One frame
// occupies consecutive messages with big-endian (frame size, byte offset).
void Put32(std::uint8_t* p, std::uint32_t v) {
    for (int i = 3; i >= 0; --i, v >>= 8) p[i] = static_cast<std::uint8_t>(v);
}

std::uint32_t Get32(const std::uint8_t* p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
           (std::uint32_t(p[2]) << 8) | p[3];
}
} // namespace

struct ReliableUdpLink::State final : Foundation::IReliableUdpServer {
    using Queue = std::list<ReliableUdpEvent>;
    struct Peer final : Foundation::IReliableUdper {
        Peer(State& owner, std::uint32_t id) : Owner(owner), Id(id) {
            // Reserve both notifications at acceptance. Moving their nodes
            // into the ordered stream cannot fail under receive pressure.
            Notices.push_back({EventType::Connected, id});
            Notices.push_back({EventType::Disconnected, id});
            Notices.back().Error.reserve(64);
        }
        State& Owner;
        const std::uint32_t Id;
        bool Connected = false, Retired = false;
        Peer* NextRetired = nullptr;
        Queue Notices, Deferred;
        std::size_t PublishedBytes = 0, PublishedFrames = 0;
        std::deque<Bytes> Out;
        std::size_t OutBytes = 0, Offset = 0;
        Bytes In;
        std::size_t Expected = 0;
        bool Blocked = false;
        bool Paused = false;
        bool Restoring = false;

        void OnConnected() override {
            if (Retired) return;
            Connected = true;
            Owner.Events.splice(Owner.Events.end(), Notices, Notices.begin());
        }
        void OnConnectFailed() override { Owner.Drop(*this, "reliable UDP connection failed"); }
        void OnDisconnected() override {
            Owner.Drop(*this, In.size() == Expected ? "reliable UDP connection closed"
                                                    : "connection closed during frame reassembly");
        }
        void OnReceive(const void* data, int size) override;
        bool AdvanceReceive();
        void ReleaseCredit();
        void Flush();
    };

    Foundation::StandaloneNet Net;
    // Nodes keep Foundation's callback targets stable during growth. A
    // retirement is visible immediately, destruction waits for dispatch to end.
    std::map<std::uint32_t, Peer> Peers;
    Peer* Retired = nullptr;
    Queue Events;
    std::array<std::uint8_t, MessageLimit> Packet;
    std::size_t Received = 0, Frames = 0, Terminals = 0, Active = 0;
    std::uint32_t First = 0, FirstRestore = 0;
    bool RestorePending = false, Wrapped = false;
    std::uint32_t Limit = 0, Next = 0;
    std::uint16_t Port = 0;
    bool LoopbackOnly = false, Listening = false;
    std::string Error;

    State() { Error.reserve(128); }
    bool Fail(std::string_view reason) { Error.assign(reason); return false; }
    bool Begin() {
        if (Listening || Active) return Fail("endpoint already active");
        if (!Net.Start()) return Fail("could not start Foundation network");
        Error.clear();
        return true;
    }
    bool Open(std::string_view ip, std::uint16_t port, std::uint32_t limit, bool loopback) {
        if (ip != "0.0.0.0" && !Unicast(ip)) return Fail("invalid listen IPv4 unicast address");
        if (!Begin()) return false;
        if (!Net.Api()->LaunchReliableUdpServer(this, std::string(ip), port,
                                                Foundation::eReliableUdpSessionPolicy::Dynamic))
            return Fail("reliable UDP bind failed on " + std::string(ip) + ":" + std::to_string(port));
        Port = LocalPort();
        Listening = true;
        LoopbackOnly = loopback;
        Limit = limit;
        return true;
    }
    bool Room(const Peer& peer, std::size_t size) const {
        if (Frames >= MaxPendingEvents || size > MaxPendingBytes - Received) return false;
        // Leave at least one largest frame and half the slots for other
        // senders. A previously lone peer may still hold the whole budget.
        return Active == 1 || (peer.PublishedFrames < MaxPendingEvents / 2 &&
            peer.PublishedBytes <= MaxPendingBytes - MaxFrameBytes &&
            size <= MaxPendingBytes - MaxFrameBytes - peer.PublishedBytes);
    }
    void Publish(Peer& peer) {
        auto& from = peer.Deferred;
        const auto size = from.front().Data.size();
        Received += size;
        ++Frames;
        peer.PublishedBytes += size;
        ++peer.PublishedFrames;
        Events.splice(Events.end(), from, from.begin());
    }
    void Consume(Peer* peer, std::size_t size) {
        Received -= size;
        --Frames;
        if (peer) {
            peer->PublishedBytes -= size;
            --peer->PublishedFrames;
        }
    }
    Peer* Find(std::uint32_t id) {
        const auto it = Peers.find(id);
        return it == Peers.end() || it->second.Retired ? nullptr : &it->second;
    }
    Peer* Allocate() {
        // Stale notices apply backpressure only if Poll is abandoned.
        // Neither live associations nor their reserved notices consume it.
        if (Terminals >= MaxPendingEvents) {
            Fail("poll pending disconnects first");
            return nullptr;
        }
        if (Peers.size() >= UINT32_MAX - Terminals) {
            Fail("reliable UDP peer identifiers exhausted");
            return nullptr;
        }
        // A retired ID may still have published frames or a close notice.
        // Check the queue only after the first wrap of the ID space.
        do {
            if (!++Next) { Wrapped = true; ++Next; }
        } while (Peers.contains(Next) || (Wrapped && std::any_of(Events.begin(), Events.end(),
                 [&](const auto& e) { return e.Peer == Next; })));
        try {
            auto& peer = Peers.try_emplace(Next, *this, Next).first->second;
            ++Active;
            return &peer;
        } catch (const std::bad_alloc&) {
            Fail("cannot allocate reliable UDP peer");
            return nullptr;
        }
    }
    void Drop(Peer& peer, std::string_view reason = {}) {
        if (std::exchange(peer.Retired, true)) return;
        peer.Connected = false;
        peer.NextRetired = Retired;
        Retired = &peer;
        --Active;
        if (!Listening) Port = 0;
        auto notice = std::prev(peer.Notices.end());
        notice->Error.assign(reason);
        Events.splice(Events.end(), peer.Notices, notice);
        ++Terminals;
        peer.Close();
    }
    bool Restore(Peer& peer) {
        const auto id = peer.Id;
        peer.ReleaseCredit();
        // Publishing a held frame can fail allocation and retire the peer.
        // Foundation dispatches subsequent fragments only during Pump.
        auto* current = Find(id);
        if (!current) return false;
        current->Restoring = current->Blocked || !current->Deferred.empty();
        RestorePending |= current->Restoring;
        return true;
    }
    // Remember a key, never a cursor into an erased target. Only Collect
    // erases nodes and it runs after this round.
    template<class Visit>
    void Rotate(std::uint32_t& first, Visit visit) {
        auto it = Peers.lower_bound(first);
        bool rotated = false;
        for (auto count = Peers.size(); count; --count) {
            if (it == Peers.end()) it = Peers.begin();
            auto& peer = (it++)->second;
            if (!peer.Connected || !visit(peer) || rotated) continue;
            first = it == Peers.end() ? 0 : it->first;
            rotated = true;
        }
    }
    void RetryRestores() {
        if (!std::exchange(RestorePending, false)) return;
        // Only explicit resumes interrupted by shared credit need a retry
        // from Poll. Rotate the first contender when a batch fills the queue.
        Rotate(FirstRestore, [&](Peer& peer) {
            if (!peer.Restoring || peer.Paused) return false;
            Restore(peer);
            return true;
        });
    }
    void Collect() {
        // Outside dispatch, destroy any remaining retired targets. Their
        // destructors detach pipes still pending a local close.
        while (Retired) {
            auto* peer = Retired;
            Retired = peer->NextRetired;
            const auto id = peer->Id;
            Peers.erase(id);
        }
    }
    Foundation::IReliableUdper* OnMallocReliableUdper(const std::string& ip, UInt16) override {
        if ((Limit && Active >= Limit) || (LoopbackOnly && !ip.starts_with("127."))) return nullptr;
        return Allocate();
    }
    void OnError(Foundation::IReliableUdper*) override { Error = "reliable UDP listener bind failed"; }
    void OnRelease() override {
        Listening = false;
        Port = 0;
        Error = "reliable UDP listener stopped";
    }
};

bool ReliableUdpLink::State::Peer::AdvanceReceive() {
    // Stop at the first fragment that cannot fit its complete frame. Do
    // not reserve global credit for a peer that may never finish writing.
    if (!Owner.Room(*this, Expected)) return false;
    if (In.size() < Expected) return true;
    try {
        Deferred.push_back({EventType::Frame, Id, std::move(In)});
    } catch (const std::bad_alloc&) {
        Owner.Drop(*this, "cannot allocate reliable UDP frame");
        return false;
    }
    Owner.Publish(*this);
    In.clear();
    Expected = 0;
    return true;
}

void ReliableUdpLink::State::Peer::ReleaseCredit() {
    // Restore older, already reassembled frames before opening the pipe.
    while (!Deferred.empty()) {
        if (!Owner.Room(*this, Deferred.front().Data.size())) return;
        Owner.Publish(*this);
    }
    if (Blocked && !AdvanceReceive()) return;
    Blocked = false;
    Resume();
}

void ReliableUdpLink::State::Peer::OnReceive(const void* data, int size) {
    if (Retired) return;
    if (!data || size < int(HeaderBytes) || size > int(MessageLimit))
        return Owner.Drop(*this, "invalid reliable UDP fragment length");
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    const std::size_t total = Get32(bytes);
    const std::size_t offset = Get32(bytes + 4);
    const std::size_t count = std::size_t(size) - HeaderBytes;
    if (total > MaxFrameBytes || offset != In.size() || offset > total ||
        (offset && total != Expected) || count != std::min(FragmentBytes, total - offset))
        return Owner.Drop(*this, "invalid reliable UDP frame size or fragment offset");
    Expected = total;
    try {
        In.insert(In.end(), bytes + HeaderBytes, bytes + size);
    } catch (const std::bad_alloc&) {
        return Owner.Drop(*this, "cannot allocate reliable UDP payload");
    }
    if (!AdvanceReceive() && !Retired) {
        // Keep exactly one in-flight frame per peer. Continue processing other
        // sessions and let Foundation apply receive credit to this one.
        Blocked = true;
        Pause();
    }
}

void ReliableUdpLink::State::Peer::Flush() {
    for (unsigned i = 0; i < 32 && !Out.empty(); ++i) {
        const auto& frame = Out.front();
        const auto n = std::min(FragmentBytes, frame.size() - Offset);
        auto* packet = Owner.Packet.data();
        Put32(packet, static_cast<std::uint32_t>(frame.size()));
        Put32(packet + 4, static_cast<std::uint32_t>(Offset));
        if (n) std::memcpy(packet + HeaderBytes, frame.data() + Offset, n);
        // False means no bytes were accepted. Leave both the queue head
        // and offset intact so a later pump retries this exact message.
        if (!Send(packet, static_cast<int>(n + HeaderBytes))) return;
        Offset += n;
        if (Offset == frame.size()) {
            OutBytes -= frame.size();
            Out.pop_front();
            Offset = 0;
        }
    }
}

ReliableUdpLink::ReliableUdpLink() : _State(std::make_unique<State>()) {}
ReliableUdpLink::~ReliableUdpLink() { Close(); }

bool ReliableUdpLink::Listen(std::uint16_t port) {
    return _State->Open("127.0.0.1", port, 0, true);
}

bool ReliableUdpLink::Listen(std::uint16_t port, std::uint32_t maxPeers) {
    if (!maxPeers) return _State->Fail("maxPeers must be positive");
    return _State->Open("127.0.0.1", port, maxPeers, true);
}

bool ReliableUdpLink::ListenDirect(std::string_view ip, std::uint16_t port) {
    return _State->Open(ip, port, 0, false);
}

bool ReliableUdpLink::ListenDirect(std::string_view ip, std::uint16_t port, std::uint32_t maxPeers) {
    if (!maxPeers) return _State->Fail("maxPeers must be positive");
    return _State->Open(ip, port, maxPeers, false);
}

bool ReliableUdpLink::Connect(std::uint16_t port) { return ConnectDirect("127.0.0.1", port); }

bool ReliableUdpLink::ConnectDirect(std::string_view ip, std::uint16_t port) {
    auto& s = *_State;
    if (!Unicast(ip)) return s.Fail("invalid destination IPv4 unicast address");
    if (!port) return s.Fail("destination port must be nonzero");
    if (!s.Begin()) return false;
    auto* peer = s.Allocate();
    if (!peer) return false;
    if (!s.Net.Api()->LaunchReliableUdper(peer, std::string(ip), port)) {
        --s.Active;
        const auto id = peer->Id;
        s.Peers.erase(id);
        return s.Fail("reliable UDP launch failed for " + std::string(ip) + ":" + std::to_string(port));
    }
    s.Port = port;
    return true;
}

std::uint16_t ReliableUdpLink::Port() const { return _State->Port; }

void ReliableUdpLink::Pump() {
    auto& s = *_State;
    s.RetryRestores();
    s.Rotate(s.First, [](State::Peer& peer) {
        peer.Flush();
        if (!peer.Paused && !peer.Restoring && peer.Blocked) peer.ReleaseCredit();
        return true;
    });
    s.Net.Update();
    s.Collect();
}

bool ReliableUdpLink::Poll(ReliableUdpEvent& event) {
    auto& s = *_State;
    if (s.Events.empty() && s.RestorePending) {
        s.RetryRestores();
        s.Collect();
    }
    if (s.Events.empty()) return false;
    event = std::move(s.Events.front());
    s.Events.pop_front();
    if (event.Type == EventType::Frame) s.Consume(s.Find(event.Peer), event.Data.size());
    else if (event.Type == EventType::Disconnected) --s.Terminals;
    return true;
}

bool ReliableUdpLink::CanQueueGameplay(std::uint32_t id, std::size_t frameBytes) const noexcept {
    const auto* peer = _State->Find(id);
    return peer && peer->Connected && frameBytes <= MaxFrameBytes && frameBytes <= MaxQueuedBytes / 2 &&
           peer->Out.size() < MaxQueuedFrames / 2 && peer->OutBytes <= MaxQueuedBytes / 2 - frameBytes;
}

bool ReliableUdpLink::Send(std::uint32_t id, std::span<const std::uint8_t> data) {
    return Enqueue(id, data, nullptr);
}

bool ReliableUdpLink::SendOwned(std::uint32_t id, Bytes&& data) {
    return Enqueue(id, data, &data);
}

bool ReliableUdpLink::Enqueue(std::uint32_t id, std::span<const std::uint8_t> data, Bytes* owner) {
    auto& s = *_State;
    auto* peer = s.Find(id);
    if (!peer || !peer->Connected) return s.Fail("peer is not connected");
    if (data.size() > MaxFrameBytes) return s.Fail("frame too large");
    if (peer->Out.size() >= MaxQueuedFrames || data.size() > MaxQueuedBytes - peer->OutBytes)
        return s.Fail("send queue full");
    try {
        // Keep the byte budget exact even if the caller reused a larger
        // scratch buffer. Allocate the queue entry before taking ownership.
        if (owner && owner->capacity() == data.size()) {
            peer->Out.emplace_back();
            peer->Out.back().swap(*owner);
        } else {
            peer->Out.emplace_back(data.begin(), data.end());
            if (owner) owner->clear();
        }
    } catch (const std::bad_alloc&) {
        return s.Fail("cannot allocate reliable UDP send buffer");
    }
    peer->OutBytes += data.size();
    s.Error.clear();
    return true;
}

bool ReliableUdpLink::Pause(std::uint32_t id) {
    auto& s = *_State;
    auto* peer = s.Find(id);
    if (!peer || !peer->Connected) return s.Fail("peer is not connected");
    s.Error.clear();
    if (peer->Paused) return true;
    peer->Paused = true;
    peer->Restoring = false;
    peer->Pause();
    // One Net.Update may already have delivered frames beyond Complete.
    // Move them off the shared queue so they cannot pin other peers' credit.
    // The pipe stays paused until these bounded frames have been restored.
    // Insert older frames before any interrupted restore, preserving order.
    const auto before = peer->Deferred.begin();
    for (auto it = s.Events.begin(); it != s.Events.end();) {
        const auto current = it++;
        if (current->Peer != id || current->Type != EventType::Frame) continue;
        s.Consume(peer, current->Data.size());
        peer->Deferred.splice(before, s.Events, current);
    }
    return true;
}

bool ReliableUdpLink::Resume(std::uint32_t id) {
    auto& s = *_State;
    auto* peer = s.Find(id);
    if (!peer || !peer->Connected) return s.Fail("peer is not connected");
    s.Error.clear();
    if (!std::exchange(peer->Paused, false)) return true;
    if (s.Restore(*peer)) return true;
    s.Collect();
    if (!s.Events.empty() && s.Events.back().Peer == id && !s.Events.back().Error.empty())
        return s.Fail(s.Events.back().Error);
    return s.Fail("peer disconnected during resume");
}

bool ReliableUdpLink::IsPaused(std::uint32_t id) const noexcept {
    const auto* peer = _State->Find(id);
    return peer && peer->Paused;
}

void ReliableUdpLink::Disconnect(std::uint32_t id) {
    if (auto* peer = _State->Find(id)) {
        _State->Drop(*peer);
        _State->Collect();
    }
}

void ReliableUdpLink::Close() {
    auto& s = *_State;
    // Stop accepting, then request each association's close while its pipe
    // still exists. Foundation emits Bye even when shutdown overtakes that
    // request. No game frames or callbacks need draining on the way out.
    s.Release();
    for (auto& [id, peer] : s.Peers) peer.Close();
    s.Net.Close();
    s.Peers.clear();
    s.Retired = nullptr;
    s.Events.clear();
    s.Received = s.Frames = s.Terminals = s.First = 0;
    s.RestorePending = false;
    s.FirstRestore = 0;
    s.Port = 0;
    s.Listening = false;
    s.Limit = s.Active = 0;
    s.Error.clear();
}

const std::string& ReliableUdpLink::LastError() const { return _State->Error; }
} // namespace GPlayer
