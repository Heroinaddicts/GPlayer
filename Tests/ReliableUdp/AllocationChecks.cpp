#include "ReliableUdpLink.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <thread>
#include <utility>

namespace {
// Only the owner thread is armed, never the Foundation network worker.
thread_local bool FailNext = false;
thread_local std::size_t PayloadSize = 0, PayloadAllocations = 0;
}

void* operator new(std::size_t size) {
    if (std::exchange(FailNext, false)) throw std::bad_alloc();
    if (PayloadSize && size >= PayloadSize) ++PayloadAllocations;
    if (auto* memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {
using Link = GFramework::Transport::ReliableUdpLink;
using Event = GFramework::Transport::ReliableUdpEvent;
using Type = GFramework::Transport::ReliableUdpEventType;

void Require(bool condition, const char* failure) {
    if (!condition) throw failure;
}

Event Next(Link& link, Link& other, Type expected) {
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(10);
    Event event;
    do {
        link.Pump();
        other.Pump();
        if (link.Poll(event)) {
            Require(event.Type == expected && event.Peer, "unexpected event");
            return event;
        }
        std::this_thread::yield();
    } while (steady_clock::now() < deadline);
    throw "missing event";
}
}

int main() try {
    Link server, client;
    Require(server.ListenDirect("127.0.0.1", 0), "listen");
    Require(client.Connect(server.Port()), "connect");
    const auto first = Next(server, client, Type::Connected).Peer;
    const auto local = Next(client, server, Type::Connected).Peer;
    const std::vector<std::uint8_t> bytes(1024, 7);
    FailNext = true;
    const bool sent = client.Send(local, bytes);
    Require(!FailNext && !sent && !client.LastError().empty(), "send allocation must reject the frame");
    Require(client.Send(local, bytes), "retry after allocation failure");
    Require(Next(server, client, Type::Frame).Data == bytes, "retry payload");

    // A large frame arrives in a caller-owned copy. Only the borrowed form
    // should allocate a second payload, even when the link must fragment it.
    const std::vector<std::uint8_t> page(128 * 1024, 17);
    const std::vector<std::uint8_t> nextPage(page.size(), 19);
    auto owned = nextPage;
    Require(!client.SendOwned(0, std::move(owned)) && owned == nextPage, "rejected send consumed the page");
    PayloadSize = page.size();
    Require(client.Send(local, page), "borrowed page");
    const auto borrowed = std::exchange(PayloadAllocations, 0);
    Require(client.SendOwned(local, std::move(owned)) && owned.empty(), "owned page");
    PayloadSize = 0;
    Require(borrowed && !PayloadAllocations, "owned send copied the payload");
    std::printf("Page bytes=%zu, borrowed payload allocations=%zu, owned=%zu\n",
                page.size(), borrowed, PayloadAllocations);
    Require(Next(server, client, Type::Frame).Data == page, "borrowed page payload");
    Require(Next(server, client, Type::Frame).Data == nextPage, "owned page payload");

    // A scratch buffer with excess capacity must not retain that capacity
    // in the bounded queue. The caller can retry if copying it fails.
    owned.reserve(page.size() * 2);
    owned.assign(bytes.begin(), bytes.end());
    FailNext = true;
    Require(!client.SendOwned(local, std::move(owned)) && !FailNext && owned == bytes,
            "allocation failure consumed scratch bytes");
    Require(client.SendOwned(local, std::move(owned)) && owned.empty() && owned.capacity() >= page.size() * 2,
            "queue retained scratch capacity");
    Require(Next(server, client, Type::Frame).Data == bytes, "scratch payload");

    // A terminal notification already has storage even when no further
    // allocations are possible. The same ID cannot fire a second event.
    FailNext = true;
    server.Disconnect(first);
    Require(std::exchange(FailNext, false), "disconnect allocated memory");
    server.Disconnect(first);
    Event e;
    Require(server.Poll(e) && e.Type == Type::Disconnected && e.Peer == first && !server.Poll(e),
            "lost or duplicate disconnect");
    Require(Next(client, server, Type::Disconnected).Peer == local, "remote close");

    // The client retains its running Net. The next allocation creates the
    // peer's map node before the provider can bind any transport callbacks.
    FailNext = true;
    const bool launched = client.Connect(server.Port());
    Require(!FailNext && !launched && !client.Port() && !client.Poll(e), "failed peer leaked state");
    Require(client.Connect(server.Port()), "retry after peer allocation failure");
    const auto replacement = Next(server, client, Type::Connected).Peer;
    Require(replacement != first && !server.Send(first, {}), "retired peer reactivated");
    Require(Next(client, server, Type::Connected).Peer != local, "local peer reused");
    Require(server.Send(replacement, bytes), "send after recovery");
    Require(Next(client, server, Type::Frame).Data == bytes, "recovery payload");
    std::puts("Allocation passed");
} catch (const char* failure) {
    std::fprintf(stderr, "%s\n", failure);
    return 1;
}
