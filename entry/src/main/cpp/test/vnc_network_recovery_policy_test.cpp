#include "common/network_generation_fence.h"
#include "vnc/vnc_network_recovery_policy.h"
#include "vnc/vnc_rfb_engine.h"
#include "vnc/vnc_transport.h"
#include "test_runner.h"

#include <atomic>
#include <condition_variable>
#include <fcntl.h>
#include <mutex>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

RDP_TEST_CASE(vnc_network_recovery_rejects_stale_and_unowned_events) {
    VncNetworkRecoveryPolicy policy;

    RDP_ASSERT(!policy.onNetworkChanged(false, 7).accepted);
    RDP_ASSERT_EQ(policy.networkGeneration(), static_cast<uint64_t>(7));
    RDP_ASSERT(!policy.networkAvailable());

    const uint64_t owner = policy.admitConnectionOwner();
    RDP_ASSERT(policy.isCurrent(owner));
    RDP_ASSERT(!policy.isCurrent(owner, true));
    RDP_ASSERT(!policy.onNetworkChanged(true, 7).accepted);
    RDP_ASSERT(!policy.onNetworkChanged(true, 6).accepted);

    const VncNetworkRecoveryAction restored =
        policy.onNetworkChanged(true, 8);
    RDP_ASSERT(restored.accepted);
    RDP_ASSERT(restored.cancelTransport);
    RDP_ASSERT(restored.reconnectAfterRetirement);
    RDP_ASSERT_EQ(restored.networkGeneration, static_cast<uint64_t>(8));
    RDP_ASSERT(policy.isCurrent(restored.token, true));
}

RDP_TEST_CASE(vnc_network_recovery_waits_offline_without_reconnect) {
    VncNetworkRecoveryPolicy policy;
    policy.admitConnectionOwner();

    const VncNetworkRecoveryAction unavailable =
        policy.onNetworkChanged(false, 20);
    RDP_ASSERT(unavailable.accepted);
    RDP_ASSERT(unavailable.cancelTransport);
    RDP_ASSERT(!unavailable.reconnectAfterRetirement);
    RDP_ASSERT(policy.isCurrent(unavailable.token));
    RDP_ASSERT(!policy.isCurrent(unavailable.token, true));

    const VncNetworkRecoveryAction available =
        policy.onNetworkChanged(true, 21);
    RDP_ASSERT(available.accepted);
    RDP_ASSERT(available.reconnectAfterRetirement);
    RDP_ASSERT(!policy.isCurrent(unavailable.token));
    RDP_ASSERT(policy.isCurrent(available.token, true));
}

RDP_TEST_CASE(vnc_network_recovery_user_action_retires_queued_reconnect) {
    VncNetworkRecoveryPolicy policy;
    policy.admitConnectionOwner();
    const VncNetworkRecoveryAction action =
        policy.onNetworkChanged(true, 30);
    RDP_ASSERT(action.accepted);

    std::mutex mutex;
    std::condition_variable condition;
    bool workerReady = false;
    bool releaseWorker = false;
    std::atomic<bool> reconnectAdmitted {true};
    std::thread worker([&]() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            workerReady = true;
        }
        condition.notify_all();
        {
            std::unique_lock<std::mutex> lock(mutex);
            condition.wait(lock, [&]() { return releaseWorker; });
        }
        reconnectAdmitted.store(
            policy.isCurrent(action.token, true), std::memory_order_release);
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait(lock, [&]() { return workerReady; });
    }

    const uint64_t retired = policy.retireConnectionOwner();
    RDP_ASSERT(policy.isRetired(retired));
    {
        std::lock_guard<std::mutex> lock(mutex);
        releaseWorker = true;
    }
    condition.notify_all();
    worker.join();

    RDP_ASSERT(!reconnectAdmitted.load(std::memory_order_acquire));
}

RDP_TEST_CASE(vnc_network_recovery_new_connect_invalidates_old_action) {
    VncNetworkRecoveryPolicy policy;
    policy.admitConnectionOwner();
    const VncNetworkRecoveryAction oldAction =
        policy.onNetworkChanged(true, 40);
    RDP_ASSERT(oldAction.accepted);

    const uint64_t replacement = policy.admitConnectionOwner();
    RDP_ASSERT(!policy.isCurrent(oldAction.token));
    RDP_ASSERT(policy.isCurrent(replacement, true));

    const VncNetworkRecoveryAction nextAction =
        policy.onNetworkChanged(true, 41);
    RDP_ASSERT(nextAction.accepted);
    RDP_ASSERT(policy.isCurrent(nextAction.token, true));
}

RDP_TEST_CASE(vnc_network_recovery_terminal_retirement_is_exact) {
    VncNetworkRecoveryPolicy policy;
    const uint64_t first = policy.admitConnectionOwner();
    const uint64_t replacement = policy.admitConnectionOwner();

    RDP_ASSERT(!policy.retireConnectionOwnerIfCurrent(first));
    RDP_ASSERT(policy.isCurrent(replacement));
    RDP_ASSERT(policy.retireConnectionOwnerIfCurrent(replacement));
    RDP_ASSERT(!policy.isCurrent(replacement));
}

RDP_TEST_CASE(vnc_transport_rejects_a_retired_network_generation_before_dns) {
    remotedesk::net::NetworkGenerationFence& fence =
        remotedesk::net::ProcessNetworkGenerationFence();
    const remotedesk::net::NetworkGenerationSnapshot captured =
        fence.snapshot();
    RDP_ASSERT(captured.generation != 0);
    RDP_ASSERT(fence.update(true, captured.generation + 1));

    VncTransportConfig config;
    config.host = "network-generation.invalid";
    config.port = 5900;
    config.transport = "direct_tcp";
    config.networkGeneration = captured.generation;
    config.cancelled = std::make_shared<std::atomic_bool>(false);
    VncTransport transport;
    std::string error;

    RDP_ASSERT(!transport.connect(config, error));
    RDP_ASSERT(error == "E-VNC-CERT-CANCELLED");
}

RDP_TEST_CASE(vnc_transport_cancels_established_read_and_write_generation) {
    int readSockets[2] = {-1, -1};
    int writeSockets[2] = {-1, -1};
    RDP_ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, readSockets), 0);
    RDP_ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, writeSockets), 0);

    remotedesk::net::NetworkGenerationFence& fence =
        remotedesk::net::ProcessNetworkGenerationFence();
    const remotedesk::net::NetworkGenerationSnapshot captured =
        fence.snapshot();
    VncTransport readTransport;
    VncTransport writeTransport;
    readTransport.adoptConnectedSocketForTesting(
        readSockets[0], captured.generation);
    writeTransport.adoptConnectedSocketForTesting(
        writeSockets[0], captured.generation);
    readSockets[0] = -1;
    writeSockets[0] = -1;
    RDP_ASSERT(fence.update(true, captured.generation + 1));

    uint8_t byte = 0;
    std::string readError;
    RDP_ASSERT(!readTransport.readExact(&byte, 1, 1000, readError));
    RDP_ASSERT(readError == "E-VNC-CERT-CANCELLED");

    const uint8_t payload = 0x5A;
    std::string writeError;
    RDP_ASSERT(!writeTransport.writeAll(&payload, 1, writeError));
    RDP_ASSERT(writeError == "E-VNC-CERT-CANCELLED");

    readTransport.close();
    writeTransport.close();
    ::close(readSockets[1]);
    ::close(writeSockets[1]);
}

RDP_TEST_CASE(vnc_failed_input_write_wakes_idle_receive_owner) {
    int stream[2];
    RDP_ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, stream), 0);
    RDP_ASSERT_EQ(::fcntl(stream[0], F_SETFL, ::fcntl(stream[0], F_GETFL) | O_NONBLOCK), 0);
    VncTransport transport;
    transport.adoptConnectedSocketForTesting(stream[0], 0);
    // Simulate an unusable send half while the receive half is still idle.
    RDP_ASSERT_EQ(::shutdown(stream[0], SHUT_WR), 0);
    uint8_t pixel = 0;
    std::string readError;
    bool readSucceeded = true;
    const auto start = std::chrono::steady_clock::now();
    std::thread receiver([&] { readSucceeded = transport.readExact(&pixel, 1, 3000, readError); });
    std::string writeError;
    const uint8_t input = 1;
    const bool sent = transport.writeAll(&input, 1, writeError);
    receiver.join();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    transport.close();
    ::close(stream[1]);
    RDP_ASSERT(!sent && !readSucceeded);
    RDP_ASSERT(!readError.empty() && !writeError.empty());
    RDP_ASSERT(elapsed < std::chrono::seconds(2));
}

RDP_TEST_CASE(vnc_small_reads_batch_available_headers_and_discard_prefetch_on_interrupt) {
    int pair[2];
    RDP_ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    VncTransport transport;
    transport.adoptConnectedSocketForTesting(pair[0], 0);
    uint8_t packet[192];
    for (size_t i = 0; i < sizeof(packet); ++i) packet[i] = static_cast<uint8_t>(i);
    RDP_ASSERT_EQ(::write(pair[1], packet, sizeof(packet)), static_cast<ssize_t>(sizeof(packet)));
    std::string error;
    uint8_t byte = 0;
    RDP_ASSERT(transport.readExact(&byte, 1, 100, error));
    RDP_ASSERT_EQ(transport.receivedBytes(), uint64_t(sizeof(packet)));
    for (unsigned i = 1; i < 180; ++i) {
        RDP_ASSERT(transport.readExact(&byte, 1, 100, error));
        RDP_ASSERT_EQ(byte, i);
    }
    transport.interrupt();
    RDP_ASSERT(!transport.readExact(&byte, 1, 100, error));
    ::close(pair[1]);
    int fresh[2];
    RDP_ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, fresh), 0);
    transport.adoptConnectedSocketForTesting(fresh[0], 0);
    RDP_ASSERT_EQ(::write(fresh[1], "Q", 1), 1);
    RDP_ASSERT(transport.readExact(&byte, 1, 100, error));
    RDP_ASSERT_EQ(byte, 'Q');
    ::close(fresh[1]);
}

RDP_TEST_CASE(vnc_interrupt_wakes_idle_reader_without_releasing_its_descriptor) {
    int pair[2];
    RDP_ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    RDP_ASSERT_EQ(::fcntl(pair[0], F_SETFL, ::fcntl(pair[0], F_GETFL) | O_NONBLOCK), 0);
    VncTransport transport;
    transport.adoptConnectedSocketForTesting(pair[0], 0);
    uint8_t byte = 0;
    bool received = true;
    std::string error;
    std::thread reader([&] { received = transport.readExact(&byte, 1, 3000, error); });
    const auto start = std::chrono::steady_clock::now();
    transport.interrupt();
    transport.interrupt();
    reader.join();
    RDP_ASSERT(!received && !error.empty());
    RDP_ASSERT(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
    RDP_ASSERT(::fcntl(pair[0], F_GETFD) >= 0);
    transport.close();
    ::close(pair[1]);

    RDP_ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    transport.adoptConnectedSocketForTesting(pair[0], 0);
    const uint8_t expected = 42;
    RDP_ASSERT_EQ(::write(pair[1], &expected, 1), 1);
    RDP_ASSERT(transport.readExact(&byte, 1, 1000, error));
    RDP_ASSERT_EQ(byte, expected);
    transport.close();
    ::close(pair[1]);
}

RDP_TEST_CASE(vnc_receive_drains_complete_update_before_peer_close) {
    int stream[2];
    RDP_ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, stream), 0);
    RDP_ASSERT_EQ(::fcntl(stream[0], F_SETFL, ::fcntl(stream[0], F_GETFL) | O_NONBLOCK), 0);
    VncTransport transport;
    transport.adoptConnectedSocketForTesting(stream[0], 0);
    uint8_t pixel = 0;
    std::string error;
    bool received = false;
    std::thread receiver([&] { received = transport.readExact(&pixel, 1, 1000, error); });
    const uint8_t lastByte = 0xA5;
    const auto sent = ::send(stream[1], &lastByte, 1, 0);
    ::close(stream[1]);
    receiver.join();
    RDP_ASSERT_EQ(sent, 1);
    RDP_ASSERT(received && pixel == lastByte);
    RDP_ASSERT(!transport.readExact(&pixel, 1, 1000, error));
    transport.close();
}

RDP_TEST_CASE(vnc_transport_happy_eyeballs_winner_is_generation_fenced) {
    const int listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    RDP_ASSERT(listener >= 0);
    sockaddr_in address {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    RDP_ASSERT_EQ(::bind(listener,
                         reinterpret_cast<sockaddr*>(&address),
                         sizeof(address)), 0);
    RDP_ASSERT_EQ(::listen(listener, 1), 0);
    socklen_t addressLength = sizeof(address);
    RDP_ASSERT_EQ(::getsockname(
        listener, reinterpret_cast<sockaddr*>(&address),
        &addressLength), 0);

    remotedesk::net::NetworkGenerationFence& fence =
        remotedesk::net::ProcessNetworkGenerationFence();
    const remotedesk::net::NetworkGenerationSnapshot captured =
        fence.snapshot();
    VncTransportConfig config;
    config.host = "127.0.0.1";
    config.port = ntohs(address.sin_port);
    config.transport = "direct_tcp";
    config.networkGeneration = captured.generation;
    config.tls = true;
    config.afterConnectRestoreForTesting = [&fence, captured]() {
        RDP_ASSERT(fence.update(true, captured.generation + 1));
    };
    VncTransport transport;
    std::string error;

    RDP_ASSERT(!transport.connect(config, error));
    RDP_ASSERT(error == "E-VNC-CERT-CANCELLED");
    RDP_ASSERT(!transport.isOpen());
    ::close(listener);
}

RDP_TEST_CASE(vnc_engine_releases_callback_owner_cycle_after_worker_exit) {
    ConnectionConfig config;
    config.vncSecurityPolicy = "secure_only";
    config.vncTls = false;

    auto holder =
        std::make_shared<std::shared_ptr<VncRfbEngine>>();
    std::shared_ptr<VncRfbEngine> engine = std::make_shared<VncRfbEngine>(
        config,
        [holder](const VideoFrame&) {
            (void)holder;
        },
        nullptr, nullptr);
    *holder = engine;
    const std::weak_ptr<VncRfbEngine> weakEngine = engine;

    RDP_ASSERT_EQ(engine->start(), 0);
    engine->waitForWorkerDone();
    engine->joinAfterWorkerDone();
    engine.reset();
    holder.reset();

    RDP_ASSERT(weakEngine.expired());
}

#if defined(RDP_NATIVE_CALLBACK_TESTING)
RDP_TEST_CASE(vnc_quiet_desktop_answers_pixel_probe_and_unresponsive_peer_reaches_terminal_state) {
    int pair[2];
    RDP_ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    RDP_ASSERT_EQ(::fcntl(pair[0], F_SETFL, ::fcntl(pair[0], F_GETFL) | O_NONBLOCK), 0);
    timeval deadline{3, 0};
    ::setsockopt(pair[1], SOL_SOCKET, SO_RCVTIMEO, &deadline, sizeof(deadline));
    ConnectionConfig config;
    config.vncMonitorRegions = false;
    VncRfbEngine engine(config, {}, {}, {});
    RDP_ASSERT(engine.initializeUpdateStreamForTesting(pair[0], 32, 16));
    std::string error;
    bool live = true;
    std::thread reader([&]{ live = engine.receiveLoopForTesting(error); });
    const uint8_t emptyUpdate[4]{};
    const uint8_t pixelUpdate[20]{0,0,0,1, 0,0,0,0,0,1,0,1,0,0,0,0, 255,255,255,0};
    const auto requestIs = [&](bool incremental, int width, int height) {
        uint8_t request[10];
        return ::recv(pair[1], request, sizeof(request), MSG_WAITALL) == sizeof(request) &&
            request[0] == 3 && request[1] == unsigned(incremental) &&
            request[2] == 0 && request[3] == 0 && request[4] == 0 && request[5] == 0 &&
            request[6] == 0 && request[7] == width && request[8] == 0 && request[9] == height;
    };
    ::write(pair[1], emptyUpdate, sizeof(emptyUpdate));
    bool ok = requestIs(false,32,16) && requestIs(false,1,1);
    if (ok) {
        ::write(pair[1], pixelUpdate, sizeof(pixelUpdate));
        ok = requestIs(true,32,16) && requestIs(false,1,1) && requestIs(false,32,16);
    }
    if (!ok) ::shutdown(pair[1], SHUT_RDWR);
    reader.join();
    ::close(pair[1]);
    RDP_ASSERT(ok);
    RDP_ASSERT(!live && error.find("stopped responding") != std::string::npos);
}

RDP_TEST_CASE(vnc_silent_monitor_switch_does_not_treat_liveness_probe_as_confirmation) {
    int sockets[2];
    RDP_ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets), 0);
    RDP_ASSERT_EQ(::fcntl(sockets[0], F_SETFL, ::fcntl(sockets[0], F_GETFL) | O_NONBLOCK), 0);
    ConnectionConfig config;
    config.vncMonitorRegions = false;
    VncRfbEngine engine(config, {}, {}, {});
    RDP_ASSERT(engine.initializeUpdateStreamForTesting(sockets[0], 32, 16));
    engine.armMonitorSwitchForTesting(1, 2);
    const uint8_t emptyUpdate[4]{};
    RDP_ASSERT_EQ(::write(sockets[1], emptyUpdate, sizeof(emptyUpdate)), sizeof(emptyUpdate));
    std::string error;
    const bool live = engine.receiveLoopForTesting(error);
    uint8_t requests[40];
    const auto bytes = ::recv(sockets[1], requests, sizeof(requests), MSG_DONTWAIT);
    ::close(sockets[1]);
    RDP_ASSERT(!live && error.find("monitor switch") != std::string::npos);
    RDP_ASSERT_EQ(bytes, 10);
    RDP_ASSERT(engine.monitorSwitchInputBlocked());
}
#endif
