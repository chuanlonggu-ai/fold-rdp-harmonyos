#include "common/fold_mesh_dial.h"
#include "test_runner.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {
struct ResetPublisher {
    ~ResetPublisher() { FoldMesh::SetPublisher({}); }
};

struct Listener {
    int fd = -1;
    uint16_t port = 0;
    bool open() {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t length = sizeof(address);
        if (fd < 0 || bind(fd, reinterpret_cast<sockaddr*>(&address), length) != 0 ||
            listen(fd, 1) != 0 || getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) != 0)
            return false;
        port = ntohs(address.sin_port);
        return true;
    }
    ~Listener() { if (fd >= 0) close(fd); }
};

bool isRequestId(const std::string& id) {
    return id.size() == 64 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

void roundTrip(bool goodProof) {
    ResetPublisher reset;
    Listener listener;
    RDP_ASSERT(listener.open());
    const std::string clientHex(64, '1');
    const std::string serverHex(64, '2');
    bool requestValid = false;
    FoldMesh::SetPublisher([&](const std::string& id, const std::string& host, uint16_t port, uint32_t timeout) {
        requestValid = isRequestId(id) && host == "authorized-peer.example" && port == 5900 && timeout == 1500;
        // Unrelated and duplicate completions must never overwrite the first real response.
        FoldMesh::Complete("unrelated-id", 0, "", "");
        FoldMesh::Complete(id, listener.port, clientHex, serverHex);
        FoldMesh::Complete(id, 0, "", "");
        return true;
    });
    bool clientVerified = false, appObserved = false, wrongProofClosed = false;
    std::thread peer([&] {
        pollfd ready{listener.fd, POLLIN, 0};
        if (poll(&ready, 1, 2000) <= 0) return;
        const int fd = accept(listener.fd, nullptr, nullptr);
        if (fd < 0) return;
        timeval timeout{2, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        std::array<unsigned char, 32> data{};
        clientVerified = recv(fd, data.data(), data.size(), MSG_WAITALL) == static_cast<ssize_t>(data.size()) &&
            std::all_of(data.begin(), data.end(), [](unsigned char byte) { return byte == 0x11; });
        if (clientVerified) {
            data.fill(goodProof ? 0x22 : 0x33);
            // Exercise fixed-length framing with two writes.
            if (send(fd, data.data(), 17, MSG_NOSIGNAL) == 17 &&
                send(fd, data.data() + 17, 15, MSG_NOSIGNAL) == 15) {
                unsigned char byte = 0;
                const auto received = recv(fd, &byte, 1, 0);
                if (received == 1 && byte == 0xab) {
                    appObserved = send(fd, &byte, 1, MSG_NOSIGNAL) == 1;
                }
                wrongProofClosed = received == 0;
            }
        }
        close(fd);
    });
    const int fd = fold_mesh_dial("authorized-peer.example", 5900, 1500);
    bool fdReady = false, echoed = false;
    if (fd >= 0) {
        fdReady = (fcntl(fd, F_GETFL) & O_NONBLOCK) == 0 && (fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0;
        unsigned char byte = 0xab;
        echoed = send(fd, &byte, 1, MSG_NOSIGNAL) == 1 && recv(fd, &byte, 1, 0) == 1 && byte == 0xab;
        close(fd);
    }
    peer.join();
    RDP_ASSERT(requestValid && clientVerified);
    RDP_ASSERT(goodProof ? (fd >= 0 && fdReady && echoed && appObserved) :
                           (fd == -1 && !appObserved && wrongProofClosed));
}
}

RDP_TEST_CASE(mesh_stream_returns_application_fd_only_after_mutual_proof) {
    roundTrip(true);
}

RDP_TEST_CASE(mesh_stream_closes_connection_on_wrong_server_proof) {
    roundTrip(false);
}

RDP_TEST_CASE(mesh_broker_requires_independent_proofs_and_new_request_ids) {
    ResetPublisher reset;
    std::vector<std::string> ids;
    FoldMesh::SetPublisher([&](const std::string& id, const std::string&, uint16_t, uint32_t timeout) {
        ids.push_back(id);
        const std::string client(64, 'a');
        FoldMesh::Complete(id, 1, client, ids.size() == 1 ? client : "invalid");
        return timeout == 30000;
    });
    RDP_ASSERT_EQ(fold_mesh_dial("127.0.0.1", 5900, 60000), -1);
    RDP_ASSERT_EQ(fold_mesh_dial("100.64.0.10", 5900, 60000), -1);
    RDP_ASSERT(ids.size() == 2 && isRequestId(ids[0]) && isRequestId(ids[1]) && ids[0] != ids[1]);
    FoldMesh::SetPublisher({});
    RDP_ASSERT_EQ(fold_mesh_dial("127.0.0.1", 5900, 500), -1);
}

RDP_TEST_CASE(mesh_broker_expires_unanswered_requests_and_honors_cancel) {
    ResetPublisher reset;
    std::string previous;
    FoldMesh::SetPublisher([&](const std::string& id, const std::string&, uint16_t, uint32_t) {
        if (!previous.empty()) FoldMesh::Complete(previous, 1, std::string(64, 'a'), std::string(64, 'b'));
        previous = id;
        return true;
    });
    const auto start = std::chrono::steady_clock::now();
    RDP_ASSERT_EQ(fold_mesh_dial("peer.example", 5900, 40), -1);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    RDP_ASSERT(elapsed >= std::chrono::milliseconds(35) && elapsed < std::chrono::seconds(1));
    RDP_ASSERT_EQ(FoldMesh::Dial("peer.example", 5900, 20000, [] { return true; }), -1);
}

RDP_TEST_CASE(vnc_mesh_probe_preserves_known_failures_and_rejects_unknown_reasons) {
    ResetPublisher reset;
    for (const std::string reason : {"grant", "timeout", "port", "device", "service", "unknown"}) {
        FoldMesh::SetPublisher([&](const std::string& id, const std::string&, uint16_t, uint32_t) {
            FoldMesh::Complete(id, 0, "", "", reason);
            return true;
        });
        const auto expected = reason == "unknown" ? "E-VNC-MESH-REQUIRED" : "E-VNC-MESH-" + reason;
        RDP_ASSERT(FoldMesh::ProbeVncBanner("peer.example", 5917, 1000, false) == expected);
    }
}
