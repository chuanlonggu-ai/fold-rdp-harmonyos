// Host regression driver. Only the OS publisher and remote desktop are fixtures.
#include "common/fold_mesh_dial.h"
#include "vnc/vnc_rfb_engine.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

using namespace std::chrono_literals;

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    const auto bridgePort = static_cast<uint16_t>(std::stoi(argv[1]));
    FoldMesh::SetPublisher([bridgePort](const std::string& id, const std::string& host,
                                        uint16_t port, uint32_t) {
        if (host != "test.example" || port != 5917) return false;
        FoldMesh::Complete(id, bridgePort, std::string(64, '1'), std::string(64, '2'));
        return true;
    });
    if (FoldMesh::ProbeVncBanner("test.example", 5917, 3000) != "rfb") return 2;
    if (FoldMesh::ProbeVncBanner("test.example", 5917, 3000) != "E-VNC-RFB-GREETING") return 3;

    ConnectionConfig config;
    config.host = "test.example";
    config.port = 5917;
    config.password = "fixture";
    config.vncSecurityPolicy = "trusted_network";
    config.vncFirstFrameTimeoutMs = 4000;
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::atomic<bool> frameReceived{false};
        VncRfbEngine engine(config, [&](const VideoFrame& f) {
            if (f.data && f.size >= 48 && f.width == 4 && f.height == 3) frameReceived = true;
        }, [](ConnectionState, const std::string& message) { std::cerr << message << '\n'; }, {});
        engine.start();
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!frameReceived && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(10ms);
        }
        if (!frameReceived) return 4;
        engine.sendText("a");
        engine.sendMouse(2, 1, MouseButton::LEFT, true);
        engine.sendMouse(2, 1, MouseButton::LEFT, false);
        const auto inputDeadline = std::chrono::steady_clock::now() + 3s;
        while (engine.state() == ConnectionState::CONNECTED && std::chrono::steady_clock::now() < inputDeadline) {
            std::this_thread::sleep_for(10ms);
        }
        engine.stop();
    }
}
