#include "ReliableUdpLink.h"
#include <Foundation/StandaloneNet.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using Link = GFramework::Transport::ReliableUdpLink;
using Event = GFramework::Transport::ReliableUdpEvent;
using Type = GFramework::Transport::ReliableUdpEventType;
using Bytes = std::vector<std::uint8_t>;
using namespace std::chrono_literals;

#define REQUIRE(expr) do { if (!(expr)) throw std::runtime_error( \
    std::string("line ") + std::to_string(__LINE__) + ": " #expr); } while (false)

template<class Step>
void Wait(Step step) {
    const auto until = std::chrono::steady_clock::now() + 25s;
    while (!step()) {
        if (std::chrono::steady_clock::now() > until) throw std::runtime_error("dispatch timeout");
        std::this_thread::sleep_for(1ms);
    }
}

Bytes Payload(std::size_t size, unsigned seed) {
    Bytes bytes(size);
    for (auto& b : bytes) {
        seed = seed * 1664525u + 1013904223u;
        b = static_cast<std::uint8_t>(seed >> 24);
    }
    return bytes;
}

struct Pair {
    Link Server, Client;
    std::uint32_t AtServer{}, AtClient{};
    void Pump() { Server.Pump(); Client.Pump(); }
    Event Next(Link& from, Type type) {
        Event e;
        Wait([&] { Pump(); return from.Poll(e); });
        if (e.Type != type) throw std::runtime_error("unexpected link event: " + e.Error);
        REQUIRE(e.Peer != 0);
        return e;
    }
    void Connect() {
        REQUIRE(Client.ConnectDirect("127.0.0.1", Server.Port()));
        REQUIRE(Client.Port() == Server.Port());
        AtServer = Next(Server, Type::Connected).Peer;
        AtClient = Next(Client, Type::Connected).Peer;
    }
    Pair() { REQUIRE(Server.Listen(0)); Connect(); }
};

void Endpoints() {
    Link link;
    REQUIRE(!link.Listen(0, 0));
    REQUIRE(link.Listen(0, 33));
    link.Close();
    REQUIRE(!link.Connect(0));
    REQUIRE(!link.ConnectDirect("0.0.0.0", 1234));
    for (std::string_view bad : {"localhost", "127.1", "1.01.2.3", "1.2.3.256", "224.1.2.3",
                                 "0.0.0.1", "127.0.0.255", "127.0.0.1:90", "127.0.0.1 "}) {
        REQUIRE(!link.ListenDirect(bad, 0, 1));
        REQUIRE(!link.ConnectDirect(bad, 1));
        REQUIRE(!link.LastError().empty() && link.Port() == 0);
    }
    REQUIRE(!link.ConnectDirect(std::string_view("127.0.0.1\0x", 11), 1));
    REQUIRE(link.ListenDirect("0.0.0.0", 0, 1));
    REQUIRE(link.Port() && !link.Connect(link.Port()));
    Link other;
    REQUIRE(!other.ListenDirect("0.0.0.0", link.Port(), 1));
    REQUIRE(!other.LastError().empty() && other.Port() == 0);
    REQUIRE(other.Connect(link.Port()));
    Event e;
    Wait([&] { other.Pump(); link.Pump(); return link.Poll(e); });
    REQUIRE(e.Type == Type::Connected);
    REQUIRE(!link.Poll(e) && e.Type == Type::Connected && e.Peer);
}

void Framing() {
    Pair pair;
    constexpr std::array<std::size_t, 9> sizes = {
        0, 1, 65527, 65528, 65529, 65535, 65536, 65537, Link::MaxFrameBytes};
    REQUIRE(!pair.Client.Send(pair.AtClient, Bytes(Link::MaxFrameBytes + 1)));
    REQUIRE(pair.Client.LastError() == "frame too large");
    for (auto n : sizes) {
        auto data = Payload(n, 7);
        REQUIRE(pair.Client.Send(pair.AtClient, data));
        REQUIRE(pair.Client.LastError().empty());
        data.assign(n, 0);
    }
    for (auto n : sizes) {
        auto frame = pair.Next(pair.Server, Type::Frame);
        REQUIRE(frame.Peer == pair.AtServer && frame.Data == Payload(n, 7));
        REQUIRE(pair.Server.Send(pair.AtServer, frame.Data));
    }
    for (auto n : sizes) {
        auto frame = pair.Next(pair.Client, Type::Frame);
        REQUIRE(frame.Peer == pair.AtClient && frame.Data == Payload(n, 7));
    }
}

void Backpressure() {
    Pair pair;
    auto& sender = pair.Client;
    auto& receiver = pair.Server;
    const auto id = pair.AtClient;
    const Bytes a = Payload(Link::MaxFrameBytes, 1), b = Payload(Link::MaxFrameBytes, 2);
    REQUIRE(!sender.CanQueueGameplay(0, 0));
    REQUIRE(!sender.CanQueueGameplay(id, SIZE_MAX));
    REQUIRE(sender.CanQueueGameplay(id, a.size()) && sender.Send(id, a));
    REQUIRE(!sender.CanQueueGameplay(id, 1) && sender.CanQueueGameplay(id, 0));
    REQUIRE(sender.Send(id, b));
    REQUIRE(!sender.Send(id, Bytes{1}) && sender.LastError() == "send queue full");
    auto retry = a;
    REQUIRE(!sender.SendOwned(id, std::move(retry)) && sender.LastError() == "send queue full" && retry == a);
    Wait([&] { pair.Pump(); return sender.SendOwned(id, std::move(retry)); });
    REQUIRE(retry.empty());
    // Pump without polling, then observe the entire published byte budget
    // in a single drain. On a slow machine the first drain can be smaller.
    for (int i = 0; i < 300; ++i) {
        pair.Pump();
        std::this_thread::sleep_for(2ms);
    }
    const std::array expected{&a, &b, &a};
    std::size_t frames = 0;
    Event pending;
    while (receiver.Poll(pending)) {
        REQUIRE(pending.Type == Type::Frame && frames < expected.size());
        REQUIRE(pending.Data == *expected[frames]);
        ++frames;
    }
    REQUIRE(frames * Link::MaxFrameBytes <= Link::MaxPendingBytes);
    std::cout << "published bytes before draining: " << frames * Link::MaxFrameBytes << '\n';
    while (frames < expected.size()) {
        REQUIRE(pair.Next(receiver, Type::Frame).Data == *expected[frames]);
        ++frames;
    }

    // Withhold polls beyond the link event and transport queue budgets.
    auto tag = [](std::size_t n) {
        return Bytes{static_cast<std::uint8_t>(n >> 8), static_cast<std::uint8_t>(n)};
    };
    std::size_t sent = 0, received = 0;
    for (; sent < Link::MaxQueuedFrames; ++sent) {
        REQUIRE(sender.CanQueueGameplay(id, 2) == (sent < Link::MaxQueuedFrames / 2));
        REQUIRE(sender.Send(id, tag(sent)));
    }
    REQUIRE(!sender.Send(id, tag(sent)) && sender.LastError() == "send queue full");
    constexpr auto goal = Link::MaxPendingEvents * 4;
    auto send = [&] {
        while (sent < goal && sender.Send(id, tag(sent))) ++sent;
        REQUIRE(sent == goal || sender.LastError() == "send queue full");
    };
    auto receive = [&] {
        Event e;
        while (receiver.Poll(e)) {
            REQUIRE(e.Type == Type::Frame && e.Peer == pair.AtServer);
            REQUIRE(e.Data == tag(received));
            ++received;
        }
    };
    // Control records must not take any frame slots.
    for (int i = 0; i < 180; ++i) {
        send();
        pair.Pump();
        std::this_thread::sleep_for(2ms);
    }
    Wait([&] { send(); pair.Pump(); return sent > Link::MaxPendingEvents; });
    receive();
    REQUIRE(received <= Link::MaxPendingEvents && sent > Link::MaxPendingEvents);
    std::cout << "sent before draining: " << sent << ", published: " << received << '\n';
    // Explicit pause is independent of the automatic receive-credit pause.
    // Freeing global slots must not cause Pump to resume this connection.
    REQUIRE(receiver.Pause(pair.AtServer));
    for (int i = 0; i < 4; ++i) pair.Pump();
    REQUIRE(!receiver.Poll(pending) && receiver.IsPaused(pair.AtServer));
    REQUIRE(receiver.Resume(pair.AtServer));
    receive();
    Wait([&] { send(); pair.Pump(); receive(); return received == goal; });
    // A control event must still fit behind the queued frames.
    sent = received = 0;
    for (int i = 0; i < 150; ++i) {
        send();
        pair.Pump();
        std::this_thread::sleep_for(2ms);
    }
    receiver.Disconnect(pair.AtServer);
    bool closed = false;
    while (receiver.Poll(pending)) {
        REQUIRE(!closed && pending.Peer == pair.AtServer);
        closed = pending.Type == Type::Disconnected;
        if (!closed) {
            REQUIRE(pending.Type == Type::Frame && pending.Data == tag(received));
            ++received;
        }
    }
    REQUIRE(closed && received <= Link::MaxPendingEvents);
}

void Pause() {
    Pair pair;
    auto& server = pair.Server;
    const auto paused = pair.AtServer;
    REQUIRE(!server.Pause(0) && !server.Resume(0));
    // Queue traffic in both directions. Pause must also hold any frames that
    // the receive callback published before the application got to Poll.
    REQUIRE(pair.Client.Send(pair.AtClient, Bytes{1}));
    REQUIRE(pair.Client.Send(pair.AtClient, Bytes{2}));
    REQUIRE(pair.Next(server, Type::Frame).Data == Bytes{1});
    REQUIRE(server.Send(paused, Bytes{3}));
    REQUIRE(server.Pause(paused) && server.Pause(paused) && server.IsPaused(paused));
    REQUIRE(server.Send(paused, Bytes{4}));
    REQUIRE(pair.Next(pair.Client, Type::Frame).Data == Bytes{3});
    REQUIRE(pair.Next(pair.Client, Type::Frame).Data == Bytes{4});
    REQUIRE(pair.Client.Send(pair.AtClient, Bytes{5}));

    Link other;
    REQUIRE(other.Connect(server.Port()));
    Event e;
    auto pump = [&] {
        pair.Pump();
        other.Pump();
        REQUIRE(!pair.Client.Poll(e));
    };
    Wait([&] { pump(); return other.Poll(e); });
    REQUIRE(e.Type == Type::Connected);
    REQUIRE(other.Send(e.Peer, Bytes{6}));
    Wait([&] { pump(); return server.Poll(e); });
    REQUIRE(e.Type == Type::Connected && e.Peer != paused);
    const auto live = e.Peer;
    Wait([&] { pump(); return server.Poll(e); });
    REQUIRE(e.Type == Type::Frame && e.Peer == live && e.Data == Bytes{6});
    REQUIRE(!server.Poll(e));
    REQUIRE(server.Resume(paused) && server.Resume(paused) && !server.IsPaused(paused));
    REQUIRE(pair.Next(server, Type::Frame).Data == Bytes{2});
    REQUIRE(pair.Next(server, Type::Frame).Data == Bytes{5});

    REQUIRE(server.Pause(paused));
    pair.Client.Close();
    REQUIRE(pair.Next(server, Type::Disconnected).Peer == paused);
    REQUIRE(!server.IsPaused(paused) && !server.Resume(paused));
}

// Drain published events first. Only the receiving link is driven here.
void Receive(Link& link, Event& event) {
    if (!link.Poll(event)) Wait([&] { link.Pump(); return link.Poll(event); });
}

void ResumeBatch() {
    Pair pair;
    auto& link = pair.Server;
    auto& from = pair.Client;
    const auto id = pair.AtServer;
    REQUIRE(link.Pause(id));
    const auto split = Payload(65537, 15);
    REQUIRE(from.Send(pair.AtClient, split));
    for (std::uint8_t i = 0; i != 64; ++i) REQUIRE(from.Send(pair.AtClient, Bytes{i}));
    REQUIRE(from.Send(pair.AtClient, {}));
    Event e;
    // Keep the association and its reverse stream active while Foundation
    // queues receive messages. No application frame may leak while paused.
    auto reverse = [&] {
        REQUIRE(link.Send(id, Bytes{99}));
        REQUIRE(pair.Next(from, Type::Frame).Data == Bytes{99});
        REQUIRE(!link.Poll(e));
    };
    for (int i = 0; i < 32; ++i) reverse();
    REQUIRE(link.Resume(id));
    REQUIRE(!link.Poll(e)); // Foundation has not dispatched the fragments yet.
    // Pump only the receiver. Pause before polling so the complete frame
    // must come from GPlayer's deferred queue on the next Resume.
    Wait([&] {
        link.Pump();
        REQUIRE(link.Pause(id) && !link.Poll(e));
        REQUIRE(link.Resume(id));
        return link.Poll(e);
    });
    REQUIRE(e.Type == Type::Frame && e.Peer == id && e.Data == split);
    REQUIRE(link.Pause(id));
    REQUIRE(from.Send(pair.AtClient, Bytes{77}));
    for (int i = 0; i < 8; ++i) reverse();
    REQUIRE(link.Resume(id));
    // The Pump that completed the split frame could publish only a prefix
    // of the short frames. Later batches need no more application sends.
    std::uint8_t received = 0;
    for (; received < 64 && link.Poll(e); ++received)
        REQUIRE(e.Type == Type::Frame && e.Peer == id && e.Data == Bytes{received});
    REQUIRE(received < 64);
    auto next = [&](const Bytes& expected) {
        Receive(link, e);
        REQUIRE(e.Type == Type::Frame && e.Peer == id && e.Data == expected);
    };
    for (; received < 64; ++received) next({received});
    next({});
    next({77});
    REQUIRE(!link.Poll(e));
}

void CheckResumeCredit(bool splitBlockedFrame) {
    // Each receive pipe fits its own batch. Together the three batches exceed
    // shared event credit. Vary whether the first refused frame is complete.
    constexpr std::size_t peers = 3, count = 200;
    constexpr auto blockedAt = Link::MaxPendingEvents - 2 * count;
    static_assert(blockedAt > 0 && blockedAt < count);
    Link server;
    REQUIRE(server.Listen(0, peers));
    std::array<Link, peers> clients;
    std::array<std::uint32_t, peers> ids{};
    const auto make = [=](std::size_t i, std::size_t n) {
        if (splitBlockedFrame && n == blockedAt) return Payload(65537, static_cast<unsigned>(i));
        return Bytes{static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(n)};
    };
    Event e;
    for (std::size_t i = 0; i < peers; ++i) {
        auto& client = clients[i];
        REQUIRE(client.Connect(server.Port()));
        Wait([&] { server.Pump(); client.Pump(); return server.Poll(e); });
        REQUIRE(e.Type == Type::Connected);
        ids[i] = e.Peer;
        REQUIRE(server.Pause(ids[i]));
        Wait([&] { server.Pump(); client.Pump(); return client.Poll(e); });
        REQUIRE(e.Type == Type::Connected);
        for (std::size_t n = 0; n < count; ++n) REQUIRE(client.Send(e.Peer, make(i, n)));
    }
    for (int round = 0; round < 48; ++round) {
        for (const auto id : ids) REQUIRE(server.Send(id, Bytes{9}));
        for (auto& client : clients) {
            Wait([&] { server.Pump(); client.Pump(); return client.Poll(e); });
            REQUIRE(e.Type == Type::Frame && e.Data == Bytes{9});
        }
        REQUIRE(!server.Poll(e));
    }
    // Stage one peer at a time without polling. Allow a Pump per message
    // (including the extra fragment) without assuming a full dispatch batch.
    for (const auto id : ids) {
        REQUIRE(server.Resume(id));
        for (std::size_t n = 0; n <= count; ++n) server.Pump();
    }
    // Re-pause with 112 unread frames and one held frame on the third peer.
    // Once all 512 slots drain, Poll can finish a complete held frame locally.
    // A missing fragment and all later messages still need Foundation Update.
    REQUIRE(server.Pause(ids.back()) && server.Resume(ids.back()));
    const auto local = Link::MaxPendingEvents + (splitBlockedFrame ? 0 : 1);
    for (std::size_t index = 0; index < peers * count; ++index) {
        if (index == local) REQUIRE(!server.Poll(e));
        if (index < local) REQUIRE(server.Poll(e));
        else Receive(server, e);
        const auto i = index / count;
        REQUIRE(e.Type == Type::Frame && e.Peer == ids[i] && e.Data == make(i, index % count));
    }
    REQUIRE(!server.Poll(e));
}

void ResumeCredit() {
    CheckResumeCredit(true);
    CheckResumeCredit(false);
}

void Lifetime() {
    Pair pair;
    const auto first = pair.AtClient;
    const auto port = pair.Server.Port();
    const auto frame = Payload(65537, 3);
    REQUIRE(pair.Server.Send(pair.AtServer, frame));
    const auto saved = pair.Next(pair.Client, Type::Frame);
    pair.Server.Disconnect(pair.AtServer);
    pair.Server.Disconnect(pair.AtServer);
    Event e;
    REQUIRE(pair.Server.Poll(e) && e.Type == Type::Disconnected && e.Peer == pair.AtServer);
    REQUIRE(!pair.Server.Poll(e));
    REQUIRE(!pair.Server.Send(pair.AtServer, {}));
    REQUIRE(pair.Next(pair.Client, Type::Disconnected).Peer == first);
    REQUIRE(!pair.Client.Port() && pair.Server.Port() == port);
    pair.Connect();
    REQUIRE(pair.AtClient != first && !pair.Client.Send(first, {}));
    REQUIRE(pair.Client.Send(pair.AtClient, Bytes(Link::MaxFrameBytes, 7)));
    pair.Client.Pump();
    pair.Client.Close();
    pair.Server.Close();
    REQUIRE(saved.Data == frame);
    for (int i = 0; i < 4; ++i) {
        REQUIRE(pair.Server.Listen(port));
        REQUIRE(pair.Client.Connect(port));
        pair.Pump();
        pair.Client.Close();
        pair.Server.Close();
        pair.Pump();
        REQUIRE(!pair.Server.Port() && !pair.Client.Port());
        REQUIRE(!pair.Server.Poll(e) && !pair.Client.Poll(e));
    }
    REQUIRE(pair.Server.Listen(port));
    pair.Connect();
    REQUIRE(pair.Client.Send(pair.AtClient, {}));
    REQUIRE(pair.Next(pair.Server, Type::Frame).Data.empty());
}

void TimelyClose() {
    // A local orderly stop must be seen without waiting for a 10 s timeout.
    // No additional Pump calls on the side that was stopped.
    for (int mode = 0; mode < 4; ++mode) {
        Pair pair;
        const bool clientStops = mode != 1;
        auto& stopped = clientStops ? pair.Client : pair.Server;
        auto& other = clientStops ? pair.Server : pair.Client;
        auto expected = clientStops ? pair.AtServer : pair.AtClient;
        std::unique_ptr<Link> extra;
        if (mode == 3) {
            // Destroy a connected, independently owned client.
            extra = std::make_unique<Link>();
            REQUIRE(extra->Connect(pair.Server.Port()));
            Event opened;
            Wait([&] { extra->Pump(); pair.Pump(); return pair.Server.Poll(opened); });
            REQUIRE(opened.Type == Type::Connected);
            expected = opened.Peer;
            REQUIRE(expected != pair.AtServer);
            Wait([&] { extra->Pump(); pair.Pump(); return extra->Poll(opened); });
            REQUIRE(opened.Type == Type::Connected);
        }
        const auto now = std::chrono::steady_clock::now();
        if (mode == 2) stopped.Disconnect(pair.AtClient);
        if (extra) extra.reset();
        else stopped.Close();
        Event e;
        Wait([&] {
            other.Pump();
            if (other.Poll(e)) return true;
            REQUIRE(std::chrono::steady_clock::now() - now < 2s);
            return false;
        });
        REQUIRE(e.Type == Type::Disconnected && e.Peer == expected);
        const auto elapsed = std::chrono::steady_clock::now() - now;
        std::cout << "close mode " << mode << " peer notified in "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms\n";
        REQUIRE(elapsed < 2s);
        if (mode == 3) {
            REQUIRE(pair.Client.Send(pair.AtClient, Bytes{42}));
            const auto surviving = pair.Next(pair.Server, Type::Frame);
            REQUIRE(surviving.Peer == pair.AtServer && surviving.Data == Bytes{42});
        }
    }
}

struct RawPeer final : Foundation::IReliableUdper {
    bool Open = false, Closed = false;
    std::vector<Bytes> Messages;
    void OnConnected() override { Open = true; }
    void OnConnectFailed() override { Closed = true; }
    void OnDisconnected() override { Closed = true; }
    void OnReceive(const void* data, int size) override {
        const auto* p = static_cast<const std::uint8_t*>(data);
        Messages.emplace_back(p, p + size);
    }
};

void ResumeDrop() {
    Link server;
    REQUIRE(server.Listen(0, 1));
    Foundation::StandaloneNet net;
    REQUIRE(net.Start());
    RawPeer remote;
    REQUIRE(net.Api()->LaunchReliableUdper(&remote, "127.0.0.1", server.Port()));
    Event e;
    Wait([&] { net.Update(); server.Pump(); return remote.Open && server.Poll(e); });
    REQUIRE(e.Type == Type::Connected);
    const auto id = e.Peer;
    REQUIRE(server.Pause(id));
    auto write = [&](Bytes msg) { REQUIRE(remote.Send(msg.data(), static_cast<int>(msg.size()))); };
    write({0,0,0,1,0,0,0,0,42});
    Bytes first(65536, 0);
    first[1] = 1;
    write(std::move(first));
    write({0,1,0,0,0,0,255,255,42}); // Offset gap in the second fragment.
    for (std::size_t i = 1; i <= 32; ++i) {
        REQUIRE(server.Send(id, Bytes{5}));
        Wait([&] { server.Pump(); net.Update(); return remote.Messages.size() == i; });
        REQUIRE(!server.Poll(e));
    }
    REQUIRE(server.Resume(id) && server.LastError().empty() && !server.IsPaused(id));
    REQUIRE(!server.Poll(e));
    Receive(server, e);
    REQUIRE(e.Peer == id && e.Type == Type::Frame && e.Data == Bytes{42});
    Receive(server, e);
    REQUIRE(e.Peer == id && e.Type == Type::Disconnected);
    REQUIRE(e.Error.find("fragment") != std::string::npos && !server.IsPaused(id));
    server.Disconnect(id);
    Wait([&] { server.Pump(); net.Update(); return remote.Closed; });
    REQUIRE(!server.Poll(e) && !server.Resume(id) && !server.Send(id, {}));
}

void Capacity() {
    constexpr std::size_t limit = 35;
    Link server;
    REQUIRE(server.Listen(0, limit));
    Foundation::StandaloneNet net;
    REQUIRE(net.Start());
    std::array<RawPeer, limit + 1> clients;
    std::set<std::uint32_t> ids;
    Event e;
    auto pump = [&] { net.Update(); server.Pump(); };
    for (std::size_t i = 0; i < limit; ++i) {
        REQUIRE(net.Api()->LaunchReliableUdper(&clients[i], "127.0.0.1", server.Port()));
        Wait([&] { pump(); return clients[i].Open && server.Poll(e); });
        REQUIRE(e.Type == Type::Connected && e.Peer && ids.insert(e.Peer).second);
        REQUIRE(server.Send(e.Peer, Bytes{static_cast<std::uint8_t>(i)}));
    }
    REQUIRE(net.Api()->LaunchReliableUdper(&clients.back(), "127.0.0.1", server.Port()));
    Wait([&] { pump(); REQUIRE(!server.Poll(e)); return clients.back().Closed; });
    for (std::size_t i = 0; i < limit; ++i) {
        Wait([&] { pump(); return !clients[i].Messages.empty(); });
        const Bytes expected{0,0,0,1,0,0,0,0,static_cast<std::uint8_t>(i)};
        REQUIRE(clients[i].Messages.front() == expected);
    }
    const auto large = Payload(Link::MaxFrameBytes, 9);
    auto& messages = clients[0].Messages;
    messages.clear();
    REQUIRE(server.Send(*ids.begin(), large));
    Wait([&] { pump(); return messages.size() >= 65; });
    REQUIRE(messages.size() == 65);
    std::size_t offset = 0;
    for (const auto& msg : messages) {
        REQUIRE(msg.size() == (offset < 64 * 65528 ? 65536 : 520));
        REQUIRE(msg[0] == 0 && msg[1] == 64 && msg[2] == 0 && msg[3] == 0);
        REQUIRE(msg[4] == 0 && msg[5] == (offset >> 16) &&
                msg[6] == ((offset >> 8) & 255) && msg[7] == (offset & 255));
        REQUIRE(std::equal(msg.begin() + 8, msg.end(), large.begin() + offset));
        offset += msg.size() - 8;
    }
    REQUIRE(offset == large.size());
    for (auto id : ids) server.Disconnect(id);
    while (server.Poll(e)) REQUIRE(e.Type == Type::Disconnected && ids.erase(e.Peer) == 1);
    REQUIRE(ids.empty());
}

void Growth() {
    // Keep the server on one port. Each independent client network owns
    // fewer than 128 UDP sockets, including the replacement.
    constexpr std::size_t count = 513, perNet = 96;
    Link server;
    REQUIRE(server.Listen(0));
    std::array<Foundation::StandaloneNet, count / perNet + 1> networks;
    for (auto& net : networks) REQUIRE(net.Start());
    auto clients = std::make_unique<RawPeer[]>(count + 3);
    std::array<std::uint32_t, count> ids{};
    std::set<std::uint32_t> active;
    auto pump = [&] {
        for (auto& net : networks) net.Update();
        server.Pump();
    };
    Event e;
    auto join = [&](std::size_t i) {
        auto* net = networks[i / perNet].Api();
        REQUIRE(net->LaunchReliableUdper(&clients[i], "127.0.0.1", server.Port()));
        Wait([&] {
            pump();
            REQUIRE(!clients[i].Closed);
            return clients[i].Open && server.Poll(e);
        });
        REQUIRE(e.Type == Type::Connected && e.Peer && active.insert(e.Peer).second);
        return e.Peer;
    };
    for (std::size_t i = 0; i < count; ++i) ids[i] = join(i);
    REQUIRE(active.size() == count);
    // Check every live route in both directions with a unique binary tag.
    auto exchange = [&](std::size_t first, std::uint8_t round) {
        auto packet = [&](std::size_t i) {
            return Bytes{0,0,0,3,0,0,0,0,round,std::uint8_t(i >> 8),std::uint8_t(i)};
        };
        for (std::size_t i = first; i < first + count; ++i) {
            auto& client = clients[i];
            client.Messages.clear();
            const auto bytes = packet(i);
            REQUIRE(client.Open && !client.Closed && client.Send(bytes.data(), int(bytes.size())));
        }
        auto remaining = active;
        Wait([&] {
            pump();
            while (server.Poll(e)) {
                REQUIRE(e.Type == Type::Frame && remaining.erase(e.Peer) == 1);
                REQUIRE(e.Data.size() == 3 && e.Data[0] == round);
                const std::size_t i = std::size_t(e.Data[1]) * 256 + e.Data[2];
                REQUIRE(i >= first && i < first + count && ids[i % count] == e.Peer);
                REQUIRE(server.Send(e.Peer, e.Data));
            }
            if (!remaining.empty()) return false;
            for (std::size_t i = first; i < first + count; ++i) {
                REQUIRE(!clients[i].Closed);
                if (clients[i].Messages.empty()) return false;
                REQUIRE(clients[i].Messages.size() == 1 && clients[i].Messages.front() == packet(i));
            }
            return true;
        });
    };
    exchange(0, 1);
    const auto old = ids.front();
    server.Disconnect(old);
    REQUIRE(server.Poll(e) && e.Type == Type::Disconnected && e.Peer == old);
    active.erase(old);
    REQUIRE(!server.Send(old, {}));
    ids.front() = join(count);
    REQUIRE(ids.front() != old && active.size() == count);
    exchange(1, 2);
    for (auto id : ids) server.Disconnect(id);
    // A stalled consumer must still be able to drain every close in order.
    // A new attempt can join once that backlog has been consumed.
    auto& rejected = clients[count + 1];
    REQUIRE(networks.back().Api()->LaunchReliableUdper(&rejected, "127.0.0.1", server.Port()));
    Wait([&] { pump(); return rejected.Closed; });
    while (server.Poll(e)) REQUIRE(e.Type == Type::Disconnected && active.erase(e.Peer) == 1);
    REQUIRE(active.empty());
    const auto fresh = join(count + 2);
    REQUIRE(server.Send(fresh, Bytes{42}));
    Wait([&] { pump(); return !clients[count + 2].Messages.empty(); });
    REQUIRE(clients[count + 2].Messages.front().back() == 42);
    std::cout << "simultaneous peers: " << count << ", bidirectional rounds: 2, replaced: 1\n";
}

void Replacement() {
    constexpr std::size_t limit = 32;
    Link server;
    REQUIRE(server.Listen(0, limit));
    Foundation::StandaloneNet net;
    REQUIRE(net.Start());
    std::array<RawPeer, limit + 1> clients;
    std::array<std::uint32_t, limit> ids{};
    auto launch = [&](RawPeer& client) {
        REQUIRE(net.Api()->LaunchReliableUdper(&client, "127.0.0.1", server.Port()));
    };
    auto pump = [&] { net.Update(); server.Pump(); };
    Event e;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        launch(clients[i]);
        Wait([&] { pump(); return clients[i].Open && server.Poll(e); });
        REQUIRE(e.Type == Type::Connected);
        ids[i] = e.Peer;
    }
    // Let the workers complete both operations without dispatching on the
    // server. The next server update visits old pipes before the new pipe.
    clients.front().Close();
    Wait([&] { net.Update(); return clients.front().Closed; });
    launch(clients.back());
    Wait([&] { net.Update(); return clients.back().Open; });
    server.Pump();
    REQUIRE(server.Poll(e) && e.Type == Type::Disconnected && e.Peer == ids.front());
    REQUIRE(server.Poll(e) && e.Type == Type::Connected && e.Peer != 0);
    const auto replacement = e.Peer;
    REQUIRE(std::find(ids.begin(), ids.end(), replacement) == ids.end());
    REQUIRE(!server.Poll(e) && !server.Send(ids.front(), {}));
    REQUIRE(server.Send(replacement, Bytes{123}));
    REQUIRE(server.Send(ids.back(), Bytes{45}));
    Wait([&] {
        pump();
        return !clients.back().Messages.empty() && !clients[ids.size() - 1].Messages.empty();
    });
    REQUIRE(clients.back().Messages.front().back() == 123);
    REQUIRE(clients[ids.size() - 1].Messages.front().back() == 45);
    REQUIRE(!server.Poll(e));
}

void InvalidFragments() {
    Link server;
    REQUIRE(server.Listen(0, 1));
    Foundation::StandaloneNet net;
    REQUIRE(net.Start());
    for (int test = 0; test < 6; ++test) {
        RawPeer remote;
        REQUIRE(net.Api()->LaunchReliableUdper(&remote, "127.0.0.1", server.Port()));
        Event e;
        auto step = [&] { net.Update(); server.Pump(); return remote.Open && server.Poll(e); };
        Wait(step);
        REQUIRE(e.Type == Type::Connected);
        const auto peer = e.Peer;
        auto write = [&](Bytes msg) { REQUIRE(remote.Send(msg.data(), static_cast<int>(msg.size()))); };
        if (test == 0) write({0,0,0,0});
        if (test == 1) write({0,64,0,1,0,0,0,0});
        if (test == 2) write({0,0,0,2,0,0,0,1,42});
        if (test == 3) write({0,0,0,2,0,0,0,0,42});
        if (test >= 4) {
            Bytes first(65536, 0);
            first[1] = 1;  // total 65536, first payload 65528
            write(std::move(first));
            if (test == 4) write({0,0,255,249,0,0,255,248,42}); // changed total
            else write({0,1,0,0,0,0,255,255,42}); // offset gap
        }
        Wait(step);
        REQUIRE(e.Type == Type::Disconnected && e.Peer == peer);
        REQUIRE(e.Error.find("fragment") != std::string::npos);
        REQUIRE(!server.Poll(e));
    }
}
} // namespace

int main(int argc, char** argv) try {
    REQUIRE(argc == 2);
    std::string_view name(argv[1]);
    if (name == "Endpoints") Endpoints();
    else if (name == "Framing") Framing();
    else if (name == "Backpressure") Backpressure();
    else if (name == "Pause") Pause();
    else if (name == "ResumeBatch") ResumeBatch();
    else if (name == "ResumeCredit") ResumeCredit();
    else if (name == "ResumeDrop") ResumeDrop();
    else if (name == "Lifetime") Lifetime();
    else if (name == "Capacity") Capacity();
    else if (name == "Growth") Growth();
    else if (name == "Replacement") Replacement();
    else if (name == "InvalidFragments") InvalidFragments();
    else if (name == "TimelyClose") TimelyClose();
    else throw std::runtime_error("unknown check");
    std::cout << name << " passed\n";
} catch (const std::exception& ex) {
    std::cerr << ex.what() << '\n';
    return 1;
}
