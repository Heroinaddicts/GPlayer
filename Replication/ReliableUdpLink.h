#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace GPlayer {

enum class ReliableUdpEventType { Connected, Frame, Disconnected };

struct ReliableUdpEvent {
    ReliableUdpEventType Type{};
    std::uint32_t Peer = 0;
    std::vector<std::uint8_t> Data;
    std::string Error;
};

// Drive and destroy on the thread that opened the link. Peer IDs are nonzero
// and local to this link. Polled events remain valid after Close.
class ReliableUdpLink final {
public:
    static constexpr std::size_t MaxFrameBytes = 4 * 1024 * 1024;
    static constexpr std::size_t MaxQueuedBytes = 8 * 1024 * 1024; // per peer
    static constexpr std::size_t MaxQueuedFrames = 256;           // per peer
    static constexpr std::size_t MaxPendingBytes = 8 * 1024 * 1024; // published receive payloads
    static constexpr std::size_t MaxPendingEvents = 512; // frame credit, independent of peer notices

    ReliableUdpLink();
    ~ReliableUdpLink();
    ReliableUdpLink(const ReliableUdpLink&) = delete;
    ReliableUdpLink& operator=(const ReliableUdpLink&) = delete;

    // Listen and Connect use IPv4 loopback. Only an explicit ListenDirect
    // with "0.0.0.0" binds all interfaces. Port zero selects a listener port.
    // Listeners grow on demand. Supply a positive limit only to restrict
    // simultaneous associations explicitly. Transport backpressure still applies.
    bool Listen(std::uint16_t port);
    bool Listen(std::uint16_t port, std::uint32_t maxPeers);
    bool Connect(std::uint16_t port);
    bool ListenDirect(std::string_view numericIpv4, std::uint16_t port);
    bool ListenDirect(std::string_view numericIpv4, std::uint16_t port, std::uint32_t maxPeers);
    bool ConnectDirect(std::string_view numericIpv4, std::uint16_t port);
    std::uint16_t Port() const; // server bind or active client destination, otherwise zero

    // Wait for Connected before sending. A failed Poll leaves event untouched.
    void Pump();
    bool Poll(ReliableUdpEvent& event);
    // Success copies a whole frame, including an empty one. When LastError()
    // is "send queue full", pump and retry the rejected frame.
    bool Send(std::uint32_t peer, std::span<const std::uint8_t> data);
    // Transfer an owned frame. Success empties data. On failure the caller
    // keeps the original contents, including when the queue cannot allocate.
    bool SendOwned(std::uint32_t peer, std::vector<std::uint8_t>&& data);
    // Non-reserving probe. Leave half the per-peer queue for control and
    // replication traffic. Send still checks the full transport budget.
    bool CanQueueGameplay(std::uint32_t peer, std::size_t frameBytes) const noexcept;
    // Call on the link's owner thread. Pause holds this peer's receive
    // delivery while Pump keeps sending and driving the transport. Resume
    // republishes frames already assembled here as shared credit permits.
    // Poll or Pump can retry those frames. Messages buffered in Foundation
    // require Pump to dispatch, even if no new traffic arrives.
    bool Pause(std::uint32_t peer);
    bool Resume(std::uint32_t peer);
    bool IsPaused(std::uint32_t peer) const noexcept;
    // Discard incomplete work, retain published events and append Disconnected.
    void Disconnect(std::uint32_t peer);
    void Close(); // Discard pending work and stop callbacks synchronously.
    const std::string& LastError() const;

private:
    bool Enqueue(std::uint32_t peer, std::span<const std::uint8_t> data, std::vector<std::uint8_t>* owner);
    struct State;
    std::unique_ptr<State> _State;
};

} // namespace GPlayer
