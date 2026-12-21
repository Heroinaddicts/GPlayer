#include "HostingControl.h"
#if defined(__APPLE__)
#include "Platforms/macOS/HostingHttp.h"
#include <CoreFoundation/CoreFoundation.h>
#elif defined(__linux__)
#include "Platforms/Linux/HostingHttp.h"
#else
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>
#endif
#include <JsonCpp/json.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace GPlayer {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
#if defined(_WIN32)
using InternetHandle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
#endif

void Require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

#if defined(__linux__)
// JsonCpp accepts arbitrary bytes inside quoted strings. Check the original
// bytes without relying on the process locale or an installed UTF-8 locale.
bool ValidUtf8(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i++]);
        if (lead < 0x80) continue;
        if (lead < 0xc2 || lead > 0xf4) return false;
        const unsigned extra = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if (text.size() - i < extra) return false;
        const auto next = static_cast<unsigned char>(text[i]);
        if ((lead == 0xe0 && next < 0xa0) || (lead == 0xed && next >= 0xa0) ||
            (lead == 0xf0 && next < 0x90) || (lead == 0xf4 && next >= 0x90)) return false;
        for (unsigned n = 0; n < extra; ++n)
            if ((text[i++] & 0xc0) != 0x80) return false;
    }
    return true;
}
#endif

Json::Value Parse(const std::string& line) {
#if defined(__APPLE__)
    const auto text = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(line.data()),
        line.size(), kCFStringEncodingUTF8, false);
    Require(text != nullptr, "Invalid UTF-8");
    CFRelease(text);
#elif defined(__linux__)
    Require(ValidUtf8(line), "Invalid UTF-8");
#else
    Require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line.data(), static_cast<int>(line.size()),
        nullptr, 0) > 0, "Invalid UTF-8");
#endif
    Json::CharReaderBuilder options;
    Json::CharReaderBuilder::strictMode(&options.settings_);
    options["stackLimit"] = 16;
    Json::Value document;
    std::istringstream input(line);
    std::string ignored;
    Require(Json::parseFromStream(options, input, &document, &ignored) && document.isObject(),
        "Invalid Hosting server JSON");
    return document;
}

Clock::time_point Deadline(const Json::Value& value) {
    Require(value.isString(), "Missing Hosting deadline");
#if !defined(_WIN32)
    // Not all standard libraries provide chrono::parse. Hosting sends UTC with up to nine fractional digits.
    using namespace std::chrono;
    const auto text = value.asString();
    constexpr auto reason = "Invalid Hosting deadline";
    Require(text.size() >= 20 && text.size() <= 30 && text.back() == 'Z' &&
        text[4] == '-' && text[7] == '-' && text[10] == 'T' && text[13] == ':' && text[16] == ':', reason);
    const auto number = [&](size_t start, size_t count) {
        unsigned n = 0;
        const auto end = text.data() + start + count;
        const auto parsed = std::from_chars(text.data() + start, end, n);
        Require(parsed.ec == std::errc{} && parsed.ptr == end, reason);
        return n;
    };
    const year_month_day date{year(static_cast<int>(number(0, 4))), month(number(5, 2)), day(number(8, 2))};
    const auto h = number(11, 2), m = number(14, 2), s = number(17, 2);
    Require(date.ok() && date.year() >= year(1970) && h < 24 && m < 60 && s < 60, reason);
    nanoseconds fraction{};
    if (text.size() != 20) {
        Require(text.size() >= 22 && text[19] == '.', reason);
        fraction = nanoseconds(number(20, text.size() - 21));
        for (auto i = text.size(); i < 30; ++i) fraction *= 10;
    }
    const auto whole = sys_days(date) + hours(h) + minutes(m) + seconds(s);
    Require(whole.time_since_epoch() <= duration_cast<seconds>(nanoseconds::max() - fraction), reason);
    const auto utc = whole + fraction;
#else
    std::istringstream input(value.asString());
    std::chrono::sys_time<std::chrono::nanoseconds> utc;
    input >> std::chrono::parse("%FT%TZ", utc);
    Require(!input.fail() && input.peek() == EOF, "Invalid Hosting deadline");
#endif
    // Convert the UTC wire value once. Do not renew on retry or wall-clock adjustments.
    const auto now = Clock::now();
    const auto wall = std::chrono::system_clock::now();
    Require(utc > wall && utc - wall <= Clock::time_point::max() - now, "Invalid or expired Hosting deadline");
    return now + std::chrono::duration_cast<Clock::duration>(utc - wall);
}

bool Identifier(const Json::Value& value) {
    if (!value.isString()) return false;
    const auto id = value.asString();
    return !id.empty() && id.size() <= 96 && id.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == std::string::npos;
}

#if defined(_WIN32)
std::wstring WidenAscii(const std::string& text) { return {text.begin(), text.end()}; }
#endif

class Controller {
#if !defined(_WIN32)
    HostingHttp Http;
#else
    InternetHandle Session{nullptr, WinHttpCloseHandle};
    InternetHandle Connection{nullptr, WinHttpCloseHandle};
    std::wstring Path, Headers;
#endif
public:
    void Open(const Json::Value& launch) {
        const auto url = launch["controlBaseUrl"].asString();
        constexpr std::string_view base = "http://127.0.0.1:";
        Require(url.starts_with(base), "Expected loopback controller");
        unsigned short port = 0;
        const auto end = url.data() + url.size();
        const auto result = std::from_chars(url.data() + base.size(), end, port);
        Require(result.ec == std::errc{} && result.ptr == end && port, "Invalid controller port");
        const auto token = launch["token"].asString();
        Require(!token.empty() && token.size() <= 1024 &&
            std::all_of(token.begin(), token.end(), [](unsigned char c) { return c >= 33 && c <= 126; }),
            "Invalid instance credential");
#if !defined(_WIN32)
        Http.Open(port, launch["instanceId"].asString(), token);
#else
        Path = L"/v1/instances/" + WidenAscii(launch["instanceId"].asString()) + L"/";
        Headers = L"Content-Type: application/json\r\nAuthorization: Bearer " + WidenAscii(token);
        Session.reset(WinHttpOpen(L"GameSproutServer", WINHTTP_ACCESS_TYPE_NO_PROXY,
            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        Require(Session && WinHttpSetTimeouts(Session.get(), 500, 500, 500, 500), "Cannot initialize server HTTP");
        Connection.reset(WinHttpConnect(Session.get(), L"127.0.0.1", port, 0));
        Require(Connection != nullptr, "Cannot initialize loopback connection");
#endif
    }

    // Zero means a transient transport error. Never follow redirects with the instance token.
    unsigned long Post(const wchar_t* action, std::string& body, Json::Value& reply, Clock::time_point limit) {
#if !defined(_WIN32)
        std::string response;
        const auto status = Http.Post(action, body, response, limit);
        if (status == 200 || status == 409) reply = Parse(response);
        return status;
#else
        InternetHandle request(WinHttpOpenRequest(Connection.get(), L"POST", (Path + action).c_str(),
            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0), WinHttpCloseHandle);
        DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
        Require(request && WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled,
            sizeof(disabled)), "Cannot configure server request");
        const auto length = static_cast<DWORD>(body.size());
        if (!WinHttpSendRequest(request.get(), Headers.c_str(), static_cast<DWORD>(Headers.size()),
            body.data(), length, length, 0) || !WinHttpReceiveResponse(request.get(), nullptr))
            return 0;
        DWORD status = 0, size = sizeof(status);
        if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            nullptr, &status, &size, nullptr)) return 0;
        if (status != 200 && status != 409) return status;
        std::string response;
        for (;;) {
            if (Clock::now() >= limit) return 0;
            char buffer[2048];
            DWORD count = 0;
            if (!WinHttpReadData(request.get(), buffer, sizeof(buffer), &count)) return 0;
            if (!count) break;
            response.append(buffer, count);
            Require(response.size() <= 16384, "Oversized server response");
        }
        reply = Parse(response);
        return status;
#endif
    }
};

using HostPhase = GameSproutHost::ServerHostPhase;

bool PositiveInteger(const Json::Value& n) {
    return (n.type() == Json::intValue || n.type() == Json::uintValue) && n.isUInt64() && n.asUInt64() > 0;
}

std::string_view StringView(const Json::Value& value) {
    const char *start, *end;
    Require(value.getString(&start, &end), "Invalid launch string");
    return {start, end};
}

Json::Value ReadLaunch() {
    std::string line;
    for (char c; std::cin.get(c) && c != '\n';) {
        Require(line.size() < 32768, "Hosting startup context too large");
        line.push_back(c);
    }
    Require(!std::cin.fail() && std::cin.peek() == EOF, "Expected one startup line followed by EOF");
    auto data = Parse(line);
    Require(data.size() == 12 && data["token"].isString() && data["controlBaseUrl"].isString() &&
        PositiveInteger(data["generation"]) && data["generation"].asUInt64() == 1, "Invalid startup envelope");
    for (const auto id : {"instanceId", "allocationId", "launchId", "profileId", "buildId"})
        Require(Identifier(data[id]), "Invalid launch identifier");
    return data;
}

struct Reply {
    unsigned long Status = 0;
    Json::Value Body;
};
}

struct HostingControl::State {
    Controller Control;
    Json::Value Envelope;
    Json::Value::Members ContextNames;
    std::vector<GameSproutHost::ServerHostContextEntry> Context;
    GameSproutHost::ServerHostLaunch Launch;
    GameSproutHost::ServerHostPhase Current = HostPhase::Starting;
    Clock::time_point Limit{}, NextReport{};
    std::optional<Clock::time_point> CountDue;
    std::uint32_t HeartbeatPlayers = 0;
    bool WaitingForEmpty = false;
    Json::UInt64 Seq = 0;
    const wchar_t* Action = nullptr;
    std::string Pending;
    // At most one in-flight request. No game callbacks or counters on the worker.
    std::future<Reply> InFlight;

    void CheckDeadline() const {
        Require(Clock::now() < Limit, "Hosting startup, lease or drain expired");
    }

    bool ReportDue(std::uint32_t players) {
        const auto now = Clock::now();
        if (now >= NextReport) return true;
        // Pending owns its sequence, serialized payload and retry deadline.
        // Only compare against the frozen count once that request was acknowledged.
        if (!Pending.empty() || Current != HostPhase::Serving) return false;
        if (players == HeartbeatPlayers) {
            CountDue.reset();
            return false;
        }
        const bool empty = players == 0;
        if (!CountDue || WaitingForEmpty != empty) {
            // Coalesce a burst of joins. Give the last departure and a
            // concurrent release a chance to share the same control exchange.
            WaitingForEmpty = empty;
            CountDue = now + (empty ? 250ms : 100ms);
        }
        return now >= *CountDue;
    }

    void Prepare(const wchar_t* action, Json::Value body) {
        body["launchId"] = Envelope["launchId"];
        body["generation"] = Envelope["generation"];
        body["seq"] = ++Seq;
        Action = action;
        Pending = Json::writeString(Json::StreamWriterBuilder{}, body);
    }

    bool Retry(const Reply& result) const {
        return !result.Status || result.Status >= 500 ||
            (Current == HostPhase::Starting && result.Status == 409 &&
                result.Body["error"]["code"] == "NOT_INITIALIZED");
    }

    Reply Post() {
        Reply result;
        result.Status = Control.Post(Action, Pending, result.Body, Limit);
        return result;
    }

    void CheckAck(const Reply& result) const {
        const auto& ack = result.Body;
        Require(result.Status == 200 && PositiveInteger(ack["ackSeq"]) && ack["ackSeq"].asUInt64() == Seq,
            "Hosting rejected server report");
    }

    bool Accept(const Reply& result) {
        CheckDeadline();
        if (Retry(result)) {
            NextReport = Clock::now() + 200ms;
            return true;
        }
        CheckAck(result);
        const auto& ack = result.Body;
        const bool readyReport = std::wstring_view(Action) == L"ready";
        Pending.clear();
        NextReport = Clock::now() + 5s;
        if (ack["directive"] == "stop") return false;
        if (ack["directive"] == "drain") {
            const auto deadline = Deadline(ack["deadline"]);
            Limit = Current == HostPhase::Draining ? std::min(Limit, deadline) : deadline;
            Current = HostPhase::Draining;
            return true;
        }
        Require(ack["directive"] == "continue" && Current != HostPhase::Draining, "Unexpected Hosting directive");
        if (Current == HostPhase::Starting && !readyReport) {
            Require(ack["state"] == "Initializing", "Unexpected startup heartbeat");
            return true;
        }
        Require(ack["state"] == "Ready", "Expected a live server lease");
        Limit = Deadline(ack["leaseExpiresAt"]);
        Current = HostPhase::Serving;
        return true;
    }

    void FinalReport(const wchar_t* action, Json::Value body) {
        // Do not replay a pending ready after the project has already stopped.
        if (InFlight.valid() && !Accept(InFlight.get())) return;
        Prepare(action, std::move(body));
        while (Clock::now() < Limit) {
            const auto result = Post();
            if (!Retry(result)) {
                CheckAck(result);
                return;
            }
            std::this_thread::sleep_for(200ms);
        }
        throw std::runtime_error("Hosting did not confirm shutdown");
    }
};

HostingControl::HostingControl() : Session(std::make_unique<State>()) {}
HostingControl::~HostingControl() = default;

void HostingControl::Open() {
    auto& s = *Session;
    s.Envelope = ReadLaunch();
    const auto& data = s.Envelope;
    s.Limit = Deadline(data["startupDeadline"]);
    s.NextReport = Clock::now() + 5s;
    s.Control.Open(data);
    s.Envelope.removeMember("token");

    const auto& listener = data["listener"];
    const auto& context = data["context"];
    Require(listener.isObject() && listener.size() == 3 && listener["host"] == "127.0.0.1" &&
        (listener["transport"] == "udp" || listener["transport"] == "tcp") &&
        PositiveInteger(listener["port"]) && listener["port"].asUInt64() <= 65535, "Invalid reserved listener");
    Require(context.isObject() && context.size() <= 16, "Invalid project context");
    s.ContextNames = context.getMemberNames();
    for (const auto& key : s.ContextNames) {
        const auto value = StringView(context[key]);
        Require(Identifier(Json::Value(key)) && !value.empty() && value.size() <= 256, "Invalid context entry");
        s.Context.push_back({key, value});
    }
    s.Launch = {StringView(data["instanceId"]), StringView(data["allocationId"]),
        StringView(data["profileId"]), StringView(data["buildId"]), StringView(data["launchId"]),
        data["generation"].asUInt64(), 1, StringView(listener["host"]),
        static_cast<std::uint16_t>(listener["port"].asUInt()), StringView(listener["transport"]), s.Context};
}

void HostingControl::CheckBuild(const std::filesystem::path& file) {
    Require(std::filesystem::is_regular_file(std::filesystem::symlink_status(file)), "Missing Game/Server.json");
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    Require(input && size > 0 && size <= 16384, "Invalid size for Game/Server.json");
    std::string bytes(static_cast<size_t>(size), '\0');
    Require(bool(input.seekg(0).read(bytes.data(), bytes.size())), "Cannot read Game/Server.json");
    const auto config = Parse(bytes);
    const auto& protocol = Session->Envelope["hostProtocol"];
    Require(config.size() == 2 && Identifier(config["buildId"]) && config["buildId"] == Session->Envelope["buildId"] &&
        PositiveInteger(config["hostProtocol"]) && config["hostProtocol"].asUInt64() == 1 &&
        PositiveInteger(protocol) && protocol.asUInt64() == 1, "Game/Server.json build or protocol mismatch");
}

const GameSproutHost::ServerHostLaunch& HostingControl::Launch() const { return Session->Launch; }
GameSproutHost::ServerHostPhase HostingControl::Phase() const { return Session->Current; }

bool HostingControl::Poll() {
    auto& s = *Session;
    s.CheckDeadline();
    if (s.InFlight.valid() && s.InFlight.wait_for(0s) == std::future_status::ready)
        return s.Accept(s.InFlight.get());
    return true;
}

void HostingControl::Report(std::uint64_t progress, bool initialized, std::uint32_t players) {
    auto& s = *Session;
    s.CheckDeadline();
    if (s.InFlight.valid()) return;
    const bool publish = initialized && s.Current == HostPhase::Starting && s.Pending.empty();
    if (!publish && !s.ReportDue(players)) return;
    if (s.Pending.empty()) {
        Json::Value body;
        if (publish) {
            body["buildId"] = s.Envelope["buildId"];
            body["hostProtocol"] = 1;
            body["listener"] = s.Envelope["listener"];
            s.Prepare(L"ready", std::move(body));
        } else {
            body["progress"] = Json::UInt64(progress);
            body["players"] = players;
            s.Prepare(L"heartbeat", std::move(body));
            s.HeartbeatPlayers = players;
            s.CountDue.reset();
        }
    }
    s.InFlight = std::async(std::launch::async, [&s]{ return s.Post(); });
}

void HostingControl::Drained() {
    Session->FinalReport(L"drained", Json::Value(Json::objectValue));
}

void HostingControl::Failed(const std::string& stage, const std::string& code) {
    Json::Value report;
    report["stage"] = stage;
    report["code"] = code;
    report["message"] = "GameSproutServer could not continue";
    Session->FinalReport(L"failed", std::move(report));
}
}
