#include "ReliableUdpLink.h"
#include <Foundation/StandaloneNet.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <deque>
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
    struct Peer final : Foundation::IReliableUdper {
        Peer(State& owner, std::uint32_t id) : Owner(owner), Id(id) {}
        State& Owner;
        std::uint32_t Id;
        bool Connected = false;
        std::deque<Bytes> Out;
        std::size_t OutBytes = 0, Offset = 0;
        Bytes In;
        std::size_t Expected = 0;
        bool Blocked = false;

        void OnConnected() override {
            Connected = true;
            --Owner.Reserved;
            Owner.Push(EventType::Connected, Id);
        }
        void OnConnectFailed() override { Owner.Drop(*this, "reliable UDP connection failed"); }
        void OnDisconnected() override {
            Owner.Drop(*this, In.size() == Expected ? "reliable UDP connection closed"
                                                    : "connection closed during frame reassembly");
        }
        void OnReceive(const void* data, int size) override;
        bool AdvanceReceive();
        void Flush();
    };

    Foundation::StandaloneNet Net;
    std::array<std::unique_ptr<Peer>, MaxPeers> Peers;
    std::deque<ReliableUdpEvent> Events;
    std::array<std::uint8_t, MessageLimit> Packet;
    std::size_t Received = 0, Reserved = 0, First = 0;
    std::uint32_t Limit = 0, Active = 0, Next = 0;
    std::uint16_t Port = 0;
    bool LoopbackOnly = false;
    std::string Error;

    bool Fail(std::string reason) { Error = std::move(reason); return false; }
    bool Begin() {
        if (Limit || Active) return Fail("endpoint already active");
        if (!Net.Start()) return Fail("could not start Foundation network");
        Error.clear();
        return true;
    }
    bool Room(std::size_t n) const { return Events.size() + Reserved + n <= MaxPendingEvents; }
    void Push(EventType type, std::uint32_t id, Bytes data = {}, std::string error = {}) {
        Received += data.size();
        Events.push_back({type, id, std::move(data), std::move(error)});
    }
    Peer* Find(std::uint32_t id) const {
        if (id) for (auto& p : Peers) if (p && p->Id == id) return p.get();
        return nullptr;
    }
    Peer* Allocate() {
        if (!Room(2)) return nullptr;
        for (auto& p : Peers) {
            // Foundation dispatch is serial. An earlier terminal callback
            // in this update has returned and its pipe was already detached.
            // Never reuse a target still closing after a receive failure.
            if (p && (p->Id || p->_Pipe)) continue;
            do { ++Next; } while (!Next || Find(Next));
            p = std::make_unique<Peer>(*this, Next);
            ++Active;
            // A terminal event must fit even when the caller stops polling.
            Reserved += 2;
            return p.get();
        }
        return nullptr;
    }
    void Drop(Peer& peer, std::string reason = {}) {
        if (!peer.Id) return;
        peer.Close();
        Reserved -= peer.Connected ? 1 : 2;
        --Active;
        if (!Limit) Port = 0;
        Push(EventType::Disconnected, std::exchange(peer.Id, 0), {}, std::move(reason));
    }
    void Collect() {
        // Outside dispatch, destroy any remaining retired targets. Their
        // destructors detach pipes still pending a local close.
        for (auto& p : Peers) if (p && !p->Id) p.reset();
    }
    Foundation::IReliableUdper* OnMallocReliableUdper(const std::string& ip, UInt16) override {
        if (Active >= Limit || (LoopbackOnly && !ip.starts_with("127."))) return nullptr;
        return Allocate();
    }
    void OnError(Foundation::IReliableUdper*) override { Error = "reliable UDP listener bind failed"; }
    void OnRelease() override {
        Limit = 0;
        Port = 0;
        Error = "reliable UDP listener stopped";
    }
};

bool ReliableUdpLink::State::Peer::AdvanceReceive() {
    // Stop at the first fragment that cannot fit its complete frame. Do
    // not reserve global credit for a peer that may never finish writing.
    if (!Owner.Room(1) || Expected > MaxPendingBytes - Owner.Received) return false;
    if (In.size() < Expected) return true;
    Owner.Push(EventType::Frame, Id, std::move(In));
    In.clear();
    Expected = 0;
    return true;
}

void ReliableUdpLink::State::Peer::OnReceive(const void* data, int size) {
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
    In.insert(In.end(), bytes + HeaderBytes, bytes + size);
    if (!AdvanceReceive()) {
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

bool ReliableUdpLink::Listen(std::uint16_t port, std::uint32_t maxPeers) {
    if (!ListenDirect("127.0.0.1", port, maxPeers)) return false;
    _State->LoopbackOnly = true;
    return true;
}

bool ReliableUdpLink::ListenDirect(std::string_view ip, std::uint16_t port, std::uint32_t maxPeers) {
    auto& s = *_State;
    if (ip != "0.0.0.0" && !Unicast(ip)) return s.Fail("invalid listen IPv4 unicast address");
    if (!maxPeers || maxPeers > MaxPeers) return s.Fail("maxPeers must be in [1,32]");
    if (!s.Begin()) return false;
    if (!s.Net.Api()->LaunchReliableUdpServer(&s, std::string(ip), port))
        return s.Fail("reliable UDP bind failed on " + std::string(ip) + ":" + std::to_string(port));
    s.Port = s.LocalPort();
    s.LoopbackOnly = false;
    s.Limit = maxPeers;
    return true;
}

bool ReliableUdpLink::Connect(std::uint16_t port) { return ConnectDirect("127.0.0.1", port); }

bool ReliableUdpLink::ConnectDirect(std::string_view ip, std::uint16_t port) {
    auto& s = *_State;
    if (!Unicast(ip)) return s.Fail("invalid destination IPv4 unicast address");
    if (!port) return s.Fail("destination port must be nonzero");
    if (!s.Begin()) return false;
    auto* peer = s.Allocate();
    if (!peer) return s.Fail("poll pending events first");
    if (!s.Net.Api()->LaunchReliableUdper(peer, std::string(ip), port)) {
        s.Reserved -= 2;
        --s.Active;
        peer->Id = 0;
        s.Collect();
        return s.Fail("reliable UDP launch failed for " + std::string(ip) + ":" + std::to_string(port));
    }
    s.Port = port;
    return true;
}

std::uint16_t ReliableUdpLink::Port() const { return _State->Port; }

void ReliableUdpLink::Pump() {
    auto& s = *_State;
    for (std::size_t i = 0; i < MaxPeers; ++i) {
        auto& peer = s.Peers[(s.First + i) % MaxPeers];
        if (!peer || !peer->Connected) continue;
        if (peer->Blocked && peer->AdvanceReceive()) {
            peer->Blocked = false;
            peer->Resume();
        }
        peer->Flush();
    }
    s.First = (s.First + 1) % MaxPeers;
    s.Net.Update();
    s.Collect();
}

bool ReliableUdpLink::Poll(ReliableUdpEvent& event) {
    auto& s = *_State;
    if (s.Events.empty()) return false;
    s.Received -= s.Events.front().Data.size();
    event = std::move(s.Events.front());
    s.Events.pop_front();
    return true;
}

bool ReliableUdpLink::Send(std::uint32_t id, std::span<const std::uint8_t> data) {
    auto& s = *_State;
    auto* peer = s.Find(id);
    if (!peer || !peer->Connected) return s.Fail("peer is not connected");
    if (data.size() > MaxFrameBytes) return s.Fail("frame too large");
    if (peer->Out.size() >= MaxQueuedFrames || data.size() > MaxQueuedBytes - peer->OutBytes)
        return s.Fail("send queue full");
    peer->Out.emplace_back(data.begin(), data.end());
    peer->OutBytes += data.size();
    s.Error.clear();
    return true;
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
    for (auto& peer : s.Peers) if (peer) peer->Close();
    s.Net.Close();
    for (auto& peer : s.Peers) peer.reset();
    s.Events.clear();
    s.Received = s.Reserved = s.First = 0;
    s.Port = 0;
    s.Limit = s.Active = 0;
    s.Error.clear();
}

const std::string& ReliableUdpLink::LastError() const { return _State->Error; }
} // namespace GPlayer
