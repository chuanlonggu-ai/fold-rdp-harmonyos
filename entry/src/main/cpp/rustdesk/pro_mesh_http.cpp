#include "rustdesk/pro_mesh_http.h"
#include "common/fold_mesh_dial.h"
#include "moonlight/runtime/MoonlightHttpResponseFraming.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <poll.h>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>

namespace RustDeskProMesh {
namespace {
using Clock = std::chrono::steady_clock;
constexpr int kTimeoutMs = 15000;
constexpr size_t kHeaderLimit = 32 * 1024;
constexpr size_t kBodyLimit = 4 * 1024 * 1024;
constexpr size_t kWireLimit = kHeaderLimit + kBodyLimit + 256 * 1024;

struct Endpoint {
    std::string host;
    std::string authority;
    std::string prefix;
    uint16_t port = 80;
};

bool visible(std::string_view text) {
    return std::all_of(text.begin(), text.end(), [](unsigned char c) { return c >= 0x21 && c <= 0x7e; });
}

bool validPath(std::string_view path) {
    return !path.empty() && path.front() == '/' && path.substr(0, 2) != "//" &&
        path.find_first_of("\\#") == std::string_view::npos && visible(path);
}

bool knownRoute(std::string_view path) {
    const auto query = path.find('?');
    const auto route = path.substr(0, query);
    if (route == "/api/ab/shared/profiles" || route == "/api/ab/peers") return true;
    return query == std::string_view::npos && (route == "/api/login" || route == "/api/logout" ||
        route == "/api/ab/personal" || route == "/api/ab/get" || route == "/api/ab");
}

bool parseEndpoint(const std::string& base, Endpoint& target) {
    if (base.size() > 4096 || base.compare(0, 7, "http://") != 0 || !visible(base) ||
        base.find_first_of("@?#\\") != std::string::npos) return false;
    const size_t slash = base.find('/', 7);
    target.authority = base.substr(7, slash == std::string::npos ? slash : slash - 7);
    if (target.authority.empty()) return false;
    if (slash != std::string::npos) {
        target.prefix = base.substr(slash);
        if (!validPath(target.prefix)) return false;
    }
    std::string_view authority(target.authority);
    size_t end = 0;
    if (authority.front() == '[') {
        const auto bracket = authority.find(']');
        if (bracket == std::string_view::npos) return false;
        target.host = std::string(authority.substr(1, bracket - 1));
        in6_addr ipv6{};
        if (inet_pton(AF_INET6, target.host.c_str(), &ipv6) != 1) return false;
        end = bracket + 1;
    } else {
        end = authority.find(':');
        if (end == std::string_view::npos) end = authority.size();
        target.host = std::string(authority.substr(0, end));
        if (target.host.empty() || target.host.size() > 253 ||
            !std::all_of(target.host.begin(), target.host.end(), [](unsigned char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '.' || c == '-';
            })) return false;
    }
    if (end == authority.size()) return true;
    if (authority[end] != ':') return false;
    auto port = authority.substr(end + 1);
    if (port.empty() || port.size() > 5) return false;
    unsigned number = 0;
    for (char c : port) {
        if (c < '0' || c > '9') return false;
        number = number * 10 + static_cast<unsigned>(c - '0');
    }
    if (!number || number > 65535) return false;
    target.port = static_cast<uint16_t>(number);
    return true;
}

struct Stream {
    int fd;
    ~Stream() { if (fd >= 0) close(fd); }
};

bool waitFor(int fd, short events, Clock::time_point deadline) {
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) return false;
        pollfd socket{fd, events, 0};
        const int result = poll(&socket, 1, static_cast<int>(left));
        if (result < 0 && errno == EINTR) continue;
        return result > 0 && !(socket.revents & (POLLERR | POLLNVAL)) &&
            ((socket.revents & events) || (events == POLLIN && (socket.revents & POLLHUP)));
    }
}

bool retryable() { return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK; }
}

Response Request(const std::string& baseUrl, const std::string& path, const std::string& method,
                 const std::string& token, const std::string& body) {
    Endpoint target;
    if (!parseEndpoint(baseUrl, target) || path.size() > 8192 || !validPath(path) ||
        !knownRoute(path) || (method != "GET" && method != "POST") ||
        (method == "GET" && !body.empty()) || body.size() > 65536 || token.size() > 16384 || !visible(token)) return {};
    const auto deadline = Clock::now() + std::chrono::milliseconds(kTimeoutMs);
    Stream stream{fold_mesh_dial(target.host.c_str(), target.port, kTimeoutMs)};
    if (stream.fd < 0) return {};
    const int flags = fcntl(stream.fd, F_GETFL);
    if (flags < 0 || fcntl(stream.fd, F_SETFL, flags | O_NONBLOCK) < 0) return {};
#ifdef SO_NOSIGPIPE
    int enabled = 1;
    if (setsockopt(stream.fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) < 0) return {};
#endif
    std::string request = method + " " + target.prefix + path + " HTTP/1.1\r\nHost: " + target.authority +
        "\r\nAccept: application/json\r\nAccept-Encoding: identity\r\nContent-Type: application/json\r\nConnection: close\r\n";
    if (!token.empty()) request += "Authorization: Bearer " + token + "\r\n";
    request += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    size_t sent = 0;
    while (sent < request.size() && waitFor(stream.fd, POLLOUT, deadline)) {
#ifdef MSG_NOSIGNAL
        constexpr int sendFlags = MSG_NOSIGNAL;
#else
        constexpr int sendFlags = 0;
#endif
        const auto n = send(stream.fd, request.data() + sent, request.size() - sent, sendFlags);
        if (n < 0 && retryable()) continue;
        if (n <= 0) return {};
        sent += static_cast<size_t>(n);
    }
    if (sent != request.size()) return {};
    std::string wire;
    char buffer[32768];
    size_t nextInspect = 0;
    size_t inspectionBudget = 256 * 1024 * 1024;
    while (waitFor(stream.fd, POLLIN, deadline)) {
        const auto n = recv(stream.fd, buffer, sizeof(buffer), 0);
        if (n < 0 && retryable()) continue;
        if (n < 0 || wire.size() + static_cast<size_t>(n) > kWireLimit) return {};
        wire.append(buffer, static_cast<size_t>(n));
        // Inspect short persistent responses immediately and batch fragmented bodies.
        pollfd pending{stream.fd, POLLIN, 0};
        if (n > 0 && wire.size() < nextInspect && poll(&pending, 1, 0) > 0) continue;
        nextInspect = wire.size() + std::max(sizeof(buffer), wire.size() / 4);
        if (wire.size() > inspectionBudget) return {};
        inspectionBudget -= wire.size();
        auto parsed = remotedesk::moonlight::inspectMoonlightHttpResponse(wire, n == 0, kHeaderLimit, kBodyLimit);
        if (parsed.complete()) {
            if (parsed.httpStatus < 200 || parsed.consumedBytes != wire.size()) return {};
            return {parsed.httpStatus, std::move(parsed.body)};
        }
        if (n == 0 || parsed.state != remotedesk::moonlight::MoonlightHttpFramingState::NeedMore) return {};
    }
    return {};
}
}
