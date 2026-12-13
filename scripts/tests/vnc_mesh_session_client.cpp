// Host regression driver. Only the OS publisher and remote desktop are fixtures.
#include "common/fold_mesh_dial.h"
#include "vnc/vnc_rfb_engine.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;

void setVpnFixture(const char* mode);

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    const std::string testRoute(argv[2]);
    const bool systemVpn = testRoute != "broker";
    const auto bridgePort = static_cast<uint16_t>(std::stoi(argv[1]));
    if (testRoute == "hover-then-down") {
        setVpnFixture("connected");
        ConnectionConfig cfg;
        cfg.host = "mac.fixture.invalid";
        cfg.port = bridgePort;
        cfg.password = "fixture";
        cfg.vncSecurityPolicy = "system_vpn";
        cfg.vncFrameRateLimit = 30;
        VncRfbEngine engine(cfg, [](const VideoFrame&) {}, [](ConnectionState, const std::string&) {}, {});
        if (engine.start() != 0) return 22;
        int x = 40;
        char action;
        while (std::cin >> action) {
            if (action == 'm') engine.sendMouse(++x, 10, static_cast<MouseButton>(-1), false);
            if (action == 'd') engine.sendMouse(x, 10, MouseButton::LEFT, true);
            if (action == 'u') engine.sendMouse(x, 10, MouseButton::LEFT, false);
            if (action == 'q') break;
        }
        engine.stop();
        return 0;
    }
    if (testRoute == "compact-progress") {
        setVpnFixture("connected");
        ConnectionConfig cfg;
        cfg.host = "mac.fixture.invalid";
        cfg.port = bridgePort;
        cfg.password = "fixture";
        cfg.vncSecurityPolicy = "system_vpn";
        cfg.vncColorDepth = "32";
        std::atomic<bool> initialized{false}, complete{false};
        VncRfbEngine engine(cfg, [&](const VideoFrame& f) {
            if (!f.data || f.width != 512 || f.height != 256) return;
            initialized = true;
            for (int y = 144; y < 152; ++y) for (int x = 448; x < 456; ++x) {
                const uint8_t* pixel = f.data + y * f.stride + x * 4;
                if (pixel[0] || pixel[1] != 255 || pixel[2]) return;
            }
            if (f.dirtyX == 448 && f.dirtyY == 144 && f.dirtyWidth == 8 && f.dirtyHeight == 8)
                std::cout << "complete compact rectangle" << std::endl;
            if (f.data[0] == 255 && f.data[1] == 255 && f.data[2] == 255) complete = true;
        }, [](ConnectionState, const std::string&) {}, {});
        if (engine.start() != 0) return 20;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!initialized && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(2ms);
        engine.sendMouse(15, 16, MouseButton::LEFT, true);
        engine.sendMouse(15, 16, MouseButton::LEFT, false);
        while (!complete && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(2ms);
        engine.stop();
        return complete ? 0 : 21;
    }
    if (testRoute == "zrle-fragments") {
        setVpnFixture("connected");
        ConnectionConfig cfg;
        cfg.host = "mac.fixture.invalid";
        cfg.port = bridgePort;
        cfg.password = "fixture";
        cfg.vncSecurityPolicy = "system_vpn";
        cfg.vncColorDepth = "32";
        std::atomic<unsigned> frames{0};
        std::atomic<bool> matches{true};
        VncRfbEngine engine(cfg, [&](const VideoFrame& f) {
            const unsigned sequence = frames.load();
            if (!f.data || f.width != 128 || f.height != 128) { matches = false; return; }
            for (unsigned y = 0; y < 128; ++y) {
                for (unsigned x = 0; x < 128; ++x) {
                    const bool moved = sequence == 1 && x < 64 && y < 64;
                    uint32_t value = (y + (moved ? 64 : 0)) * 128 + x + (moved ? 64 : 0) + 1;
                    value = (value ^ (value >> 16)) * 0x45d9f3bU;
                    value = (value ^ (value >> 16)) * 0x45d9f3bU;
                    const uint8_t* p = f.data + y * f.stride + x * 4;
                    if (p[0] != uint8_t(value) || p[1] != uint8_t(value >> 8) ||
                        p[2] != uint8_t(value >> 16) || p[3] != 255) matches = false;
                }
            }
            ++frames;
        }, [](ConnectionState, const std::string&) {}, {});
        if (engine.start() != 0) return 18;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (frames.load() < 2 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(5ms);
        engine.stop();
        return matches.load() && frames.load() == 2 ? 0 : 19;
    }
    if (testRoute == "pointer-priority") {
        setVpnFixture("connected");
        ConnectionConfig cfg;
        cfg.host = "mac.fixture.invalid";
        cfg.port = bridgePort;
        cfg.password = "fixture";
        cfg.vncSecurityPolicy = "system_vpn";
        cfg.vncFrameRateLimit = 30;
        std::atomic<unsigned> frames{0};
        std::atomic<bool> farPixelShown{false};
        VncRfbEngine engine(cfg, [&](const VideoFrame& f) {
            if (f.data && f.width == 1024 && f.height == 512) {
                ++frames;
                if (f.dirtyX == 0 && f.dirtyY == 0 && f.dirtyWidth == 1 && f.dirtyHeight == 1 &&
                    f.data[0] == 255 && f.data[1] == 255 && f.data[2] == 255) farPixelShown = true;
            }
        }, [](ConnectionState, const std::string&) {}, {});
        if (engine.start() != 0) return 16;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (frames.load() < 2 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(2ms);
        std::this_thread::sleep_for(20ms);
        for (int i = 0; i < 3; ++i) {
            engine.sendMouse(1012, 503, MouseButton::LEFT, true);
            engine.sendMouse(1012, 503, MouseButton::LEFT, false);
        }
        while (frames.load() < 3 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(2ms);
        std::this_thread::sleep_for(220ms);
        engine.stop();
        return frames.load() >= 3 && farPixelShown.load() ? 0 : 17;
    }
    if (testRoute == "copy-prefix") {
        setVpnFixture("connected");
        ConnectionConfig cfg;
        cfg.host = "mac.fixture.invalid";
        cfg.port = bridgePort;
        cfg.password = "fixture";
        cfg.vncSecurityPolicy = "system_vpn";
        cfg.vncFrameRateLimit = 15;
        std::atomic<bool> complete{false};
        VncRfbEngine engine(cfg, [&](const VideoFrame& f) {
            // Last update blacks the first pixel. The two lower rows must
            // still be white, including the overlapping copied source row.
            if (f.data && f.width == 4 && f.height == 3 && f.data[0] == 0 &&
                f.data[f.stride] == 255 && f.data[2*f.stride] == 255) complete = true;
        }, [](ConnectionState, const std::string&) {}, {});
        if (engine.start() != 0) return 13;
        const auto deadline = std::chrono::steady_clock::now() + 4s;
        while (!complete && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(5ms);
        engine.stop();
        return complete ? 0 : 14;
    }
    const char* host = systemVpn ? "mac.fixture.invalid" : "test.example";
    const uint16_t port = systemVpn ? bridgePort : 5917;
    if (systemVpn) {
        const std::pair<const char*, const char*> denied[] = {
            {"inventory-error","INVENTORY"}, {"offline","NOT-VISIBLE"}, {"wifi","NOT-VISIBLE"},
            {"capabilities-error","BEARER"}, {"properties-error","PROPERTIES"},
            {"unrouted","ROUTE"}, {"exit","ROUTE"}, {"other-interface","INTERFACE"},
            {"denied","BIND"}, {"withdrawn","RECHECK"}, {"wrong-source","SOURCE"}
        };
        for (const auto& test : denied) {
            setVpnFixture(test.first);
            if (FoldMesh::ProbeVncBanner(host, port, 3000, true) != std::string("E-VNC-VPN-") + test.second) return 6;
        }
        setVpnFixture(testRoute == "legacy" ? "default-vpn" : "connected");
        // Same exported entry point as legacy RDP and RustDesk; no publisher exists.
        const int stream = fold_system_vpn_dial(host, port, 3000);
        char witness;
        if (stream < 0 || ::read(stream, &witness, 1) != 1 || witness != 'P') return 15;
        ::close(stream);
    } else FoldMesh::SetPublisher([bridgePort](const std::string& id, const std::string& host,
                                        uint16_t port, uint32_t) {
        if (host != "test.example" || port != 5917) return false;
        FoldMesh::Complete(id, bridgePort, std::string(64, '1'), std::string(64, '2'));
        return true;
    });
    if (FoldMesh::ProbeVncBanner(host, port, 3000, systemVpn) != "rfb") return 2;
    if (FoldMesh::ProbeVncBanner(host, port, 3000, systemVpn) != "E-VNC-RFB-GREETING") return 3;

    ConnectionConfig config;
    config.host = host;
    config.port = port;
    config.password = "fixture";
    config.vncSecurityPolicy = testRoute == "legacy" ? "trusted_network" :
        (systemVpn ? "system_vpn" : "backtopc");
    config.vncFirstFrameTimeoutMs = 4000;
    for (int attempt = 0; attempt < 2; ++attempt) {
        config.vncFrameRateLimit = 15;
        std::atomic<bool> frameReceived{false};
        VncRfbEngine engine(config, [&](const VideoFrame& f) {
            if (f.data && f.size >= 48 && f.width == 4 && f.height == 3 && !frameReceived.load()) {
                engine.sendText("a"); // Wire-visible receipt from the production frame callback.
                frameReceived = true;
            }
        }, [](ConnectionState, const std::string& message) { std::cerr << message << '\n'; }, {});
        engine.start();
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!frameReceived && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(10ms);
        }
        if (!frameReceived) return 4;
        engine.sendMouse(2, 1, MouseButton::LEFT, true);
        engine.sendMouse(2, 1, MouseButton::LEFT, false);
        const auto inputDeadline = std::chrono::steady_clock::now() + 3s;
        while (engine.state() == ConnectionState::CONNECTED && std::chrono::steady_clock::now() < inputDeadline) {
            std::this_thread::sleep_for(10ms);
        }
        engine.stop();
    }

    config.vncFrameRateLimit = 60;
    {
        std::atomic<unsigned> delivered{0};
        VncRfbEngine engine(config, [&](const VideoFrame& f) {
            if (f.width == 512 && f.height == 128 && f.data && f.data[0] == 0)
                ++delivered;
        }, [](ConnectionState, const std::string&) {}, {});
        if (engine.start() != 0) return 8;
        const auto deadline = std::chrono::steady_clock::now() + 6s;
        while (delivered < 7 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(5ms);
        engine.stop();
        if (delivered != 7) return 9;
    }

    {
        std::atomic<unsigned> pictures{0};
        VncRfbEngine engine(config, [&](const VideoFrame& f) {
            if (f.width == 4 && f.height == 3 && f.data) ++pictures;
        }, [](ConnectionState, const std::string&) {}, {});
        if (engine.start() != 0) return 10;
        auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!pictures && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(5ms);
        if (pictures != 1) return 11;
        // A quiet peer gets no early full refresh. An actual input then has
        // to rescue a missing damage notification on the same connection.
        std::this_thread::sleep_for(2500ms);
        engine.sendMouse(2, 1, MouseButton::LEFT, true);
        engine.sendMouse(2, 1, MouseButton::LEFT, false);
        deadline = std::chrono::steady_clock::now() + 4s;
        while (pictures < 2 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(5ms);
        engine.stop();
        if (pictures != 2) return 12;
    }

    if (systemVpn) {
        setVpnFixture("offline");
        std::string reason;
        if (FoldMesh::DialVnc(host, port, 2000, {}, true, &reason) >= 0 || reason != "E-VNC-VPN-NOT-VISIBLE") return 7;
        return 0;
    }

    config.vncMonitorRegions = true;
    config.vncFirstFrameTimeoutMs = 800;
    std::atomic<bool> selected{false};
    std::atomic<bool> resized{false};
    std::atomic<bool> layoutPreserved{false};
    bool copied = false, repaired = false, staleFrame = false;
    VncRfbEngine monitorEngine(config, [&](const VideoFrame& frame) {
        if (frame.width == 8960 && !selected.exchange(true)) {
            monitorEngine.setMonitorRegion({8960, 2270, 2560, 0, 2560, 1600}, true);
        }
        if (frame.width == 8960 && frame.dirtyX == 2561) copied = frame.data[2561 * 4] == 255;
        if (frame.width == 8960 && frame.dirtyX == 2562) staleFrame = true;
        if (frame.width == 8960 && frame.dirtyX < 0 && frame.data[2562 * 4] == 255) repaired = true;
        if (frame.width == 8960 && frame.dirtyX < 0 && !monitorEngine.screenLayout().empty()) {
            // A stale caller must not expand a reported screen to the composite canvas.
            layoutPreserved = !monitorEngine.setMonitorRegion({8960, 2270, 0, 0, 8960, 2270}, true);
        }
        if (frame.width == 1600 && frame.height == 900) resized = true;
    }, [](ConnectionState, const std::string&) {}, {});
    monitorEngine.start();
    const auto deadline = std::chrono::steady_clock::now() + 6s;
    while (monitorEngine.state() != ConnectionState::ERROR &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(10ms);
    }
    monitorEngine.stop();
    if (!resized || !layoutPreserved || !copied || !repaired || staleFrame) return 5;
}
