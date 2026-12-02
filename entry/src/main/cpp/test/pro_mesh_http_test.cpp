#include "rustdesk/pro_mesh_http.h"
#include "common/fold_mesh_dial.h"
#include <cstdlib>
#include <cstdio>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

namespace {
int nextFd = -1;
unsigned dialCount = 0;
std::string lastHost;
uint16_t lastPort = 0;

void check(bool value, const char* name) {
    if (!value) { std::fprintf(stderr, "FAILED %s\n", name); std::exit(1); }
}

RustDeskProMesh::Response fixture(const std::string& base, const std::string& reply,
                                  std::string& received) {
    int ends[2];
    check(socketpair(AF_UNIX, SOCK_STREAM, 0, ends) == 0, "socket pair");
    nextFd = ends[0];
    check(write(ends[1], reply.data(), reply.size()) == static_cast<ssize_t>(reply.size()), "fixture reply");
    shutdown(ends[1], SHUT_WR);
    auto response = RustDeskProMesh::Request(base, "/api/login", "POST", "fixture-token", "{}");
    char buffer[2048];
    const auto n = read(ends[1], buffer, sizeof(buffer));
    received.assign(buffer, n > 0 ? static_cast<size_t>(n) : 0);
    close(ends[1]);
    return response;
}
}

// A single synthetic, in-process socket. The test binary never resolves or connects a network address.
extern "C" int fold_mesh_dial(const char* host, uint16_t port, uint32_t timeoutMs) {
    ++dialCount;
    lastHost = host;
    lastPort = port;
    check(timeoutMs > 0 && timeoutMs <= 15000, "dial budget");
    const int fd = nextFd;
    nextFd = -1;
    return fd;
}

int main() {
    std::string wire;
    auto reply = fixture("http://node.test:21114/panel", "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}", wire);
    check(reply.status == 200 && reply.body == "{}", "content length");
    check(dialCount == 1 && lastHost == "node.test" && lastPort == 21114, "one authenticated stream");
    check(wire.find("POST /panel/api/login HTTP/1.1\r\nHost: node.test:21114\r\n") == 0 &&
        wire.find("\r\nAuthorization: Bearer fixture-token\r\n") != std::string::npos &&
        wire.substr(wire.size() - 4) == "\r\n{}", "origin form and headers");

    reply = fixture("http://[fd7a::1]", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\n{}\r\n0\r\n\r\n", wire);
    check(reply.status == 200 && reply.body == "{}" && lastHost == "fd7a::1" && lastPort == 80, "chunked IPv6");
    reply = fixture("http://node.test", "HTTP/1.0 200 OK\r\n\r\n{}", wire);
    check(reply.status == 200 && reply.body == "{}", "close-delimited");
    unsigned before = dialCount;
    reply = fixture("http://node.test", "HTTP/1.1 307 Redirect\r\nLocation: http://other.test\r\nContent-Length: 0\r\n\r\n", wire);
    check(reply.status == 307 && dialCount == before + 1, "redirect not followed");
    reply = fixture("http://node.test", "HTTP/1.1 200 OK\r\nContent-Length: 4194305\r\n\r\n", wire);
    check(reply.status == 0, "bounded response");
    reply = fixture("http://node.test", "HTTP/1.1 200 OK\r\nContent-Length: 8\r\n\r\n{}", wire);
    check(reply.status == 0, "short response");
    before = dialCount;
    check(!RustDeskProMesh::Request("http://node.test", "/api/login", "POST", "bad\nheader", "{}").status, "header");
    check(!RustDeskProMesh::Request("http://user@node.test", "/api/login", "POST", "", "{}").status, "userinfo");
    check(!RustDeskProMesh::Request("http://node.test:65536", "/api/login", "POST", "", "{}").status, "port");
    check(!RustDeskProMesh::Request("http://node.test", "//other.test", "POST", "", "{}").status, "authority");
    check(!RustDeskProMesh::Request("http://node.test", "/api/unknown", "POST", "", "{}").status, "route");
    check(!RustDeskProMesh::Request("http://node.test", "/api/login", "POST", "", std::string(65537, 'x')).status, "body");
    check(dialCount == before, "invalid request rejected before dial");
    check(!RustDeskProMesh::Request("http://node.test", "/api/login", "POST", "", "{}").status &&
        dialCount == before + 1, "unavailable authenticated stream fails once");
    std::puts("RustDesk Pro mesh HTTP transport checks passed");
}
