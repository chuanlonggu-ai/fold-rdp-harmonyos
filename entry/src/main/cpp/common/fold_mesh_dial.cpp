#include "fold_mesh_dial.h"
#include "system_vpn_dial.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace FoldMesh {
namespace {
using Clock = std::chrono::steady_clock;
using Key = std::array<unsigned char, 32>;
struct Request {
    std::condition_variable changed;
    bool done = false;
    std::string reason;
    uint16_t port = 0;
    Key client{}, server{};
    ~Request() {
        OPENSSL_cleanse(client.data(), client.size());
        OPENSSL_cleanse(server.data(), server.size());
    }
};
std::mutex mutex;
Publisher publisher;
std::map<std::string, std::shared_ptr<Request>> pending;

bool decode(const std::string& text, Key& out) {
    if (text.size() != out.size() * 2) return false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        const int digit = ch >= '0' && ch <= '9' ? ch - '0' :
                          ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
        if (digit < 0) return false;
        if (i % 2 == 0) out[i / 2] = static_cast<unsigned char>(digit << 4);
        else out[i / 2] |= static_cast<unsigned char>(digit);
    }
    return true;
}

bool waitSocket(int fd, short events, Clock::time_point deadline, const std::function<bool()>& cancelled) {
    while (!cancelled || !cancelled()) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) break;
        pollfd slot{fd, events, 0};
        int status = poll(&slot, 1, static_cast<int>(std::min<int64_t>(left, 100)));
        if (status > 0) return (slot.revents & events) != 0;
        if (status < 0 && errno != EINTR) break;
    }
    return false;
}

bool exchangeProof(int fd, unsigned char* data, size_t length, bool sending,
                   Clock::time_point deadline, const std::function<bool()>& cancelled) {
    while (length > 0 && waitSocket(fd, sending ? POLLOUT : POLLIN, deadline, cancelled)) {
        const ssize_t count = sending ? send(fd, data, length, MSG_NOSIGNAL) : recv(fd, data, length, 0);
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
        if (count <= 0) return false;
        data += count;
        length -= static_cast<size_t>(count);
    }
    return length == 0;
}

int connectLoopback(Request& request, Clock::time_point deadline, const std::function<bool()>& cancelled) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(request.port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int error = 0;
    socklen_t errorSize = sizeof(error);
    Key received{};
    const int flags = fcntl(fd, F_GETFL);
    const bool ok = flags >= 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 &&
        fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 &&
        (connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 || errno == EINPROGRESS) &&
        waitSocket(fd, POLLOUT, deadline, cancelled) &&
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &errorSize) == 0 && error == 0 &&
        exchangeProof(fd, request.client.data(), request.client.size(), true, deadline, cancelled) &&
        exchangeProof(fd, received.data(), received.size(), false, deadline, cancelled) &&
        CRYPTO_memcmp(received.data(), request.server.data(), received.size()) == 0 &&
        (!cancelled || !cancelled()) && fcntl(fd, F_SETFL, flags) == 0;
    OPENSSL_cleanse(received.data(), received.size());
    if (ok) return fd;
    close(fd);
    return -1;
}
}

void SetPublisher(Publisher publish) {
    std::lock_guard<std::mutex> lock(mutex);
    publisher = std::move(publish);
    for (auto& item : pending) {
        item.second->port = 0;
        item.second->done = true;
        item.second->changed.notify_one();
    }
}

void Complete(const std::string& id, uint16_t port, const std::string& client, const std::string& server,
              const std::string& reason) {
    std::lock_guard<std::mutex> lock(mutex);
    const auto it = pending.find(id);
    if (it == pending.end() || it->second->done) return;
    auto& request = *it->second;
    if (port && decode(client, request.client) && decode(server, request.server) &&
        CRYPTO_memcmp(request.client.data(), request.server.data(), request.client.size()) != 0) request.port = port;
    if (!port && (reason == "device" || reason == "grant" || reason == "timeout" ||
                  reason == "port" || reason == "service")) request.reason = "E-VNC-MESH-" + reason;
    request.done = true;
    request.changed.notify_one();
}

int Dial(const char* host, uint16_t port, uint32_t timeoutMs, const std::function<bool()>& cancelled,
         std::string* failure) {
    if (failure) *failure = "E-VNC-MESH-REQUIRED";
    if (!host || !*host || strnlen(host, 256) > 255 || !port || !timeoutMs || (cancelled && cancelled())) return -1;
    for (const char* p = host; *p; ++p) {
        if (static_cast<unsigned char>(*p) < 0x21 || *p == '/' || *p == '@' || *p == '\\') return -1;
    }
    timeoutMs = std::min<uint32_t>(timeoutMs, 30000);
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    Key random{};
    if (RAND_bytes(random.data(), random.size()) != 1) return -1;
    const char hex[] = "0123456789abcdef";
    std::string id;
    for (const auto byte : random) { id.push_back(hex[byte >> 4]); id.push_back(hex[byte & 15]); }
    auto request = std::make_shared<Request>();
    Publisher publish;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!publisher || pending.size() >= 32) {
            if (failure) *failure = "E-VNC-MESH-service";
            return -1;
        }
        publish = publisher;
        if (!pending.emplace(id, request).second) return -1;
    }
    bool dispatched = false;
    try {
        dispatched = publish(id, host, port, timeoutMs);
    } catch (...) {
        // A failing platform dispatch cannot leave this request registered.
    }
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (dispatched && !request->done && Clock::now() < deadline && (!cancelled || !cancelled())) {
            request->changed.wait_until(lock, std::min(deadline, Clock::now() + std::chrono::milliseconds(100)));
        }
        pending.erase(id);
    }
    if (!dispatched || !request->port || Clock::now() >= deadline || (cancelled && cancelled())) {
        if (failure) {
            if (!dispatched) *failure = "E-VNC-MESH-service";
            else if (!request->reason.empty()) *failure = request->reason;
            else if (Clock::now() >= deadline) *failure = "E-VNC-MESH-timeout";
        }
        return -1;
    }
    return connectLoopback(*request, deadline, cancelled);
}
int DialVnc(const char* host, uint16_t port, uint32_t timeoutMs, const std::function<bool()>& cancelled,
            bool systemVpn, std::string* failure) {
    if (systemVpn) return remotedesk::net::DialSystemVpn(host, port, timeoutMs, cancelled, failure);
    return Dial(host, port, timeoutMs, cancelled, failure);
}

std::string ProbeVncBanner(const char* host, uint16_t port, uint32_t timeoutMs, bool systemVpn) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    std::string failure;
    const int fd = DialVnc(host, port, timeoutMs, {}, systemVpn, &failure);
    if (fd < 0) return failure;
    char banner[12]{};
    size_t used = 0;
    while (used < sizeof(banner) && waitSocket(fd, POLLIN, deadline, {})) {
        const ssize_t n = recv(fd, banner + used, sizeof(banner) - used, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (n <= 0) break;
        used += size_t(n);
    }
    close(fd);
    const auto digits = [](const char* p) {
        return std::all_of(p, p + 3, [](char c) { return c >= '0' && c <= '9'; });
    };
    if (used == sizeof(banner) && memcmp(banner, "RFB ", 4) == 0 && digits(banner + 4) &&
        banner[7] == '.' && digits(banner + 8) && banner[11] == '\n') return "rfb";
    return "E-VNC-RFB-GREETING";
}
}

extern "C" __attribute__((visibility("default"))) int fold_mesh_dial(const char* host, uint16_t port, uint32_t timeout_ms) {
    try {
        return FoldMesh::Dial(host, port, timeout_ms, {});
    } catch (...) {
        return -1;
    }
}


extern "C" __attribute__((visibility("default"))) int fold_system_vpn_dial(
        const char* host, uint16_t port, uint32_t timeoutMs) {
    try {
        return remotedesk::net::DialSystemVpn(host, port, timeoutMs, {}, nullptr);
    } catch (...) {
        return -1;
    }
}
