/**
 * vnc_rfb_engine.cpp - bounded RFB 3.3/3.7/3.8 client implementation.
 *
 * Supported encodings are intentionally small and auditable: bounded ZRLE,
 * Raw, CopyRect, Cursor, DesktopSize and LastRect. Every rectangle, cursor
 * mask, compressed input and decompressed output is checked before use. The
 * engine never calls the shared video decoder.
 */
#include "vnc_rfb_engine.h"
#include "render/visible_worker_qos.h"
#include <arpa/inet.h>
#include "vnc_des.h"
#include "render/raw_frame_damage.h"
#include "vnc_desktop_geometry.h"
#include "vnc_rfb_protocol.h"
#include "vnc_transport_policy.h"

#include "common/network_generation_fence.h"
#include "common/safe_log.h"
#if defined(VNC_DIAGNOSTICS) && VNC_DIAGNOSTICS
#define VNC_DIAGNOSTICS_ENABLED 1
#elif !defined(VNC_DIAGNOSTICS) && (defined(__OHOS__) || defined(__MUSL__))
#define VNC_DIAGNOSTICS_ENABLED 1
#else
#define VNC_DIAGNOSTICS_ENABLED 0
#endif

#if VNC_DIAGNOSTICS_ENABLED
#if defined(__OHOS__) || defined(__MUSL__)
#include <hilog/log.h>
#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0009
#define LOG_TAG "VNC_RFB_ENGINE"
#define VNC_DIAG_INFO(...) OH_LOG_INFO(LOG_APP, __VA_ARGS__)
#define VNC_DIAG_WARN(...) OH_LOG_WARN(LOG_APP, __VA_ARGS__)
#else
#define VNC_DIAG_INFO(...) do { } while (0)
#define VNC_DIAG_WARN(...) do { } while (0)
#endif
#else
#define VNC_DIAG_INFO(...) do { } while (0)
#define VNC_DIAG_WARN(...) do { } while (0)
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <cstdlib>
#include <deque>
#include <memory>

namespace {

constexpr size_t kMaxReasonBytes = 64 * 1024;
constexpr size_t kMaxZrleDecodedBytes = 64 * 1024 * 1024;
constexpr size_t kMaxZrleCompressedBytes = 64 * 1024 * 1024;
constexpr size_t kMaxClipboardBytes = 1024 * 1024;
constexpr int kMaxSecurityTypes = 64;
constexpr uint32_t kMaxUpdateRectangles = 4096;

uint64_t nowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool checkedPixelBytes(int width, int height, size_t bytesPerPixel, size_t& bytes) {
    if (width <= 0 || height <= 0 || bytesPerPixel == 0) return false;
    const size_t w = static_cast<size_t>(width);
    const size_t h = static_cast<size_t>(height);
    if (w > std::numeric_limits<size_t>::max() / h) return false;
    const size_t pixels = w * h;
    if (pixels > std::numeric_limits<size_t>::max() / bytesPerPixel) return false;
    bytes = pixels * bytesPerPixel;
    return true;
}

void appendU32(std::vector<uint8_t>& output, uint32_t value) {
    output.push_back(static_cast<uint8_t>((value >> 24) & 0xFF));
    output.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    output.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    output.push_back(static_cast<uint8_t>(value & 0xFF));
}

void secureClear(std::string& value) {
    if (!value.empty()) {
        volatile char* data = value.data();
        for (size_t index = 0; index < value.size(); ++index) data[index] = '\0';
    }
    value.clear();
}

} // namespace

namespace {

// A self-stop can happen from a state/frame callback running on the RFB
// worker. Keep the engine alive until that worker returns, then join it from
// this owner handoff thread. The engine is not detached or reclaimed early.
class VncDeferredJoiner {
public:
    VncDeferredJoiner() : worker_([this]() { run(); }) {}

    void enqueue(std::shared_ptr<VncRfbEngine> engine) {
        if (!engine) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) {
                // The explicit app-scope owner has been shut down. Keep the
                // engine in the caller's owner rather than silently dropping
                // a joinable worker or detaching it.
                pending_.push_back(std::move(engine));
                return;
            }
            pending_.push_back(std::move(engine));
        }
        condition_.notify_one();
    }

    bool drainWithin(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        return condition_.wait_for(lock, timeout, [this]() {
            return pending_.empty() && active_ == 0;
        });
    }

    bool shutdownWithin(std::chrono::milliseconds timeout) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        condition_.notify_all();
        std::unique_lock<std::mutex> lock(mutex_);
        const bool done = condition_.wait_until(lock, deadline, [this]() {
            return workerDone_;
        });
        lock.unlock();
        if (!done || !worker_.joinable() ||
            worker_.get_id() == std::this_thread::get_id()) {
            return done && !worker_.joinable();
        }
        worker_.join();
        return true;
    }

    std::size_t remaining() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return pending_.size() + active_;
    }

private:
    void run() {
        for (;;) {
            std::shared_ptr<VncRfbEngine> engine;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                condition_.wait(lock, [this]() {
                    return stopping_ || !pending_.empty();
                });
                if (pending_.empty() && stopping_) {
                    workerDone_ = true;
                    condition_.notify_all();
                    return;
                }
                engine = std::move(pending_.front());
                pending_.pop_front();
                ++active_;
            }
            // Do not let one stalled engine block completed engines behind it.
            // The owner polls independent done fences and keeps every live
            // engine retained until its own worker exits.
            engine->requestStop();
            if (!engine->workerDoneForDeferredJoin()) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    pending_.push_back(std::move(engine));
                    --active_;
                }
                condition_.notify_all();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            engine->joinAfterWorkerDone();
            std::lock_guard<std::mutex> lock(mutex_);
            --active_;
            condition_.notify_all();
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<std::shared_ptr<VncRfbEngine>> pending_;
    bool stopping_ = false;
    bool workerDone_ = false;
    std::size_t active_ = 0;
    // run() may start immediately and must observe fully initialized state.
    std::thread worker_;
};

std::mutex g_deferredJoinerOwnerMutex;
VncDeferredJoiner* g_deferredJoinerOwner = nullptr;

VncDeferredJoiner& deferredJoiner() {
    std::lock_guard<std::mutex> lock(g_deferredJoinerOwnerMutex);
    if (g_deferredJoinerOwner == nullptr) {
        g_deferredJoinerOwner = new VncDeferredJoiner();
    }
    return *g_deferredJoinerOwner;
}

} // namespace

VncRfbEngine::VncRfbEngine(const ConnectionConfig& config, VideoFrameCallback frameCallback,
                           StateCallback stateCallback, CursorCallback cursorCallback,
                           uint64_t networkGeneration)
    : config_(config), frameCallback_(std::move(frameCallback)),
      stateCallback_(std::move(stateCallback)),
      cursorCallback_(std::move(cursorCallback)),
      networkGeneration_(networkGeneration == 0
          ? remotedesk::net::ProcessNetworkGenerationFence().snapshot().generation
          : networkGeneration) { requestFps_ = config.vncFrameRateLimit; }

VncRfbEngine::~VncRfbEngine() {
    if (worker_.joinable() && !stopWithin(std::chrono::milliseconds(500))) {
        // A live engine must remain in the explicit deferred owner. Reaching
        // this destructor with an unfinished worker is a lifecycle contract
        // violation; aborting is fail-closed and bounded, whereas stop()
        // would hide an unbounded join and risk reclaiming callback state.
        std::abort();
    }
}

int VncRfbEngine::start() {
    if (worker_.joinable()) return -16;
    stopRequested_.store(false, std::memory_order_release);
    lastFramebufferRequestAtMs_.store(0, std::memory_order_release);
    lastPointerMotionMs_.store(0);
    firstHoverAfterIdleMs_.store(0);
    largeTransfers_ = 0;
    presentedCompleteUpdate_ = false;
    slowCaptureUntilMs_.store(0);
    lastVisualInputMs_.store(0);
    updateHeaderMs_.store(0);
    lastCompleteUpdateMs_.store(0);
    // Publish CONNECTING before creating the worker.  The ArkTS session
    // waiter polls getConnectionState immediately after NAPI connect returns;
    // exposing the default DISCONNECTED state during this scheduling window
    // makes it tear down a healthy VNC attempt before TCP can begin.
    state_.store(ConnectionState::CONNECTING, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(workerStateMutex_);
        workerDone_ = false;
    }
    try {
        worker_ = std::thread(&VncRfbEngine::run, this);
    } catch (const std::exception&) {
        {
            std::lock_guard<std::mutex> lock(workerStateMutex_);
            workerDone_ = true;
        }
        workerStateCv_.notify_all();
        clearSensitiveConfig();
        releaseCallbacks();
        return -12;
    }
    return 0;
}

void VncRfbEngine::requestStop() {
    const bool wasRequested = stopRequested_.exchange(true, std::memory_order_acq_rel);
    pendingMonitor_.store(-1, std::memory_order_release);
    monitorSwitchInputBlocked_.store(false, std::memory_order_release);
    monitorSwitchFencePhase_.store(0, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(monitorSwitchMutex_);
        monitorSwitchLastResult_ = "disconnected";
    }
#if defined(RDP_NATIVE_CALLBACK_TESTING)
    if (!wasRequested) {
        std::function<void()> observer;
        {
            std::lock_guard<std::mutex> lock(callbackMutex_);
            observer = stopObserver_;
        }
        if (observer) observer();
    }
#else
    (void)wasRequested;
#endif
    transport_.interrupt();
    {
        std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
        requestWake_.notify_all();
    }
}

bool VncRfbEngine::isWorkerThread() const {
    return worker_.joinable() && worker_.get_id() == std::this_thread::get_id();
}

void VncRfbEngine::deferStopAndJoin(std::unique_ptr<VncRfbEngine> engine) {
    if (!engine) return;
    deferStopAndJoin(std::shared_ptr<VncRfbEngine>(std::move(engine)));
}

void VncRfbEngine::deferStopAndJoin(std::shared_ptr<VncRfbEngine> engine) {
    if (!engine) return;
    engine->requestStop();
    deferredJoiner().enqueue(std::move(engine));
}

bool VncRfbEngine::drainDeferredJoinsWithin(std::chrono::milliseconds timeout) {
    return deferredJoiner().drainWithin(timeout);
}

bool VncRfbEngine::shutdownDeferredJoinsWithin(std::chrono::milliseconds timeout) {
    VncDeferredJoiner* owner = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_deferredJoinerOwnerMutex);
        owner = g_deferredJoinerOwner;
    }
    if (owner == nullptr) return true;
    const bool done = owner->shutdownWithin(timeout);
    if (done) {
        std::lock_guard<std::mutex> lock(g_deferredJoinerOwnerMutex);
        if (g_deferredJoinerOwner == owner) {
            g_deferredJoinerOwner = nullptr;
            // The worker is joined, but callers that already obtained the raw
            // owner reference may still be returning from a method. Retain the
            // retired owner until process exit rather than racing its delete.
        }
    }
    return done;
}

std::size_t VncRfbEngine::deferredJoinRemaining() {
    std::lock_guard<std::mutex> lock(g_deferredJoinerOwnerMutex);
    return g_deferredJoinerOwner == nullptr ? 0 : g_deferredJoinerOwner->remaining();
}

void VncRfbEngine::stop() {
    requestStop();
    if (isWorkerThread()) {
        // The owning adapter transfers its shared engine to the reaper.
        setState(ConnectionState::DISCONNECTED, "VNC 已断开");
        return;
    }
    if (stopWithin(std::chrono::milliseconds(500))) {
        return;
    }
    // A public stop must never wait beyond its fixed budget. Production
    // engines are shared-owned by VncAdapter; keep the complete engine and
    // its callback state in the same app-scope reaper until the done fence.
    try {
        auto retained = shared_from_this();
        deferStopAndJoin(std::move(retained));
    } catch (const std::bad_weak_ptr&) {
        // A stack/unique test engine cannot be safely retained after this
        // call. Fail closed rather than destroying a live worker or blocking
        // in a default destructor.
        std::abort();
    }
}

bool VncRfbEngine::stopWithin(std::chrono::milliseconds timeout) {
    requestStop();
    if (isWorkerThread()) {
        setState(ConnectionState::DISCONNECTED, "VNC 已断开");
        return false;
    }
    if (!worker_.joinable()) {
        clearSensitiveConfig();
        setState(ConnectionState::DISCONNECTED, "VNC 已断开");
        releaseCallbacks();
        return true;
    }
    std::unique_lock<std::mutex> lock(workerStateMutex_);
    if (!workerStateCv_.wait_for(lock, timeout, [this]() { return workerDone_; })) {
        return false;
    }
    lock.unlock();
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) {
        worker_.join();
    }
    clearSensitiveConfig();
    setState(ConnectionState::DISCONNECTED, "VNC 已断开");
    releaseCallbacks();
    return true;
}

void VncRfbEngine::waitForWorkerDone() {
    std::unique_lock<std::mutex> lock(workerStateMutex_);
    workerStateCv_.wait(lock, [this]() { return workerDone_ || !worker_.joinable(); });
}

void VncRfbEngine::joinAfterWorkerDone() {
    if (!worker_.joinable() || isWorkerThread()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(workerStateMutex_);
        if (!workerDone_) {
            return;
        }
    }
    worker_.join();
}

bool VncRfbEngine::workerDoneForDeferredJoin() const {
    std::lock_guard<std::mutex> lock(workerStateMutex_);
    return workerDone_ || !worker_.joinable();
}

ConnectionState VncRfbEngine::state() const {
    return state_.load(std::memory_order_acquire);
}

std::string VncRfbEngine::lastStateMessage() const {
    std::lock_guard<std::mutex> lock(stateMessageMutex_);
    return lastStateMessage_;
}

bool VncRfbEngine::keepsLocalCursorDuringBootstrap() const {
    return keepLocalCursorDuringBootstrap_.load(std::memory_order_acquire);
}

void VncRfbEngine::run() {
    struct WorkerDone {
        VncRfbEngine* engine;
        ~WorkerDone() {
            {
                std::lock_guard<std::mutex> lock(engine->workerStateMutex_);
                engine->workerDone_ = true;
            }
            engine->workerStateCv_.notify_all();
        }
    } workerDone {this};
    struct CallbackRelease {
        VncRfbEngine* engine;
        ~CallbackRelease() { engine->releaseCallbacks(); }
    } callbackRelease {this};
    setState(ConnectionState::CONNECTING, "VNC 正在连接");
    std::string error;
    if (networkGenerationInvalidated()) {
        setState(ConnectionState::RECONNECTING,
                 "VNC 网络已变化，等待重新解析端点");
        clearSensitiveConfig();
        return;
    }
    if (config_.vncSecurityPolicy.empty()) config_.vncSecurityPolicy = "secure_only";
    if (config_.vncSecurityPolicy == "secure_only" && !config_.vncTls) {
        setState(ConnectionState::ERROR, "VNC 安全策略要求 TLS");
        clearSensitiveConfig();
        return;
    }
    if (!vncNativeTransportIsAvailable(config_.vncTransport)) {
        setState(ConnectionState::ERROR, "E-VNC-MESH-GATEWAY");
        clearSensitiveConfig();
        return;
    }
    // 首帧超时是“连接后等待第一帧”的上限；不能把同一个 15 秒值复用作
    // 后续每条服务器消息的空闲超时，否则服务器短暂停顿（例如切换应用
    // 动画间隙）时客户端会阻塞最多 15 秒才重发增量请求，表现为“卡很久
    // 才一帧一帧挪过去”。ioTimeoutMs_ 仍保护大矩形（22.5MB 全帧）读取。
    if (config_.vncFirstFrameTimeoutMs > 0) {
        ioTimeoutMs_ = std::max(1000, config_.vncFirstFrameTimeoutMs);
    }
    idleTimeoutMs_ = 5000;

    VncTransportConfig transportConfig;
    transportConfig.transport = config_.vncTransport;
    transportConfig.host = config_.host;
    transportConfig.port = config_.port;
    transportConfig.serverName = config_.vncServerName;
    transportConfig.tls = config_.vncTls;
    transportConfig.systemVpn = config_.vncSecurityPolicy != "backtopc";
    transportConfig.connectTimeoutMs = config_.vncConnectTimeoutMs;
    transportConfig.websocketPath = config_.vncGatewayPath.empty() ? "/vnc" : config_.vncGatewayPath;
    transportConfig.repeaterMode = config_.vncRepeaterMode;
    transportConfig.repeaterTarget = config_.vncRepeaterTarget;
    transportConfig.expectedCertificateFingerprintSha256 =
        config_.vncExpectedCertificateFingerprintSha256;
    transportConfig.cancelled = std::shared_ptr<std::atomic_bool>(
        &stopRequested_, [](std::atomic_bool*) {});
    transportConfig.networkGeneration = networkGeneration_;
    if (config_.vncTransport == "ultravnc_repeater") {
        if (!config_.vncGatewayHost.empty()) transportConfig.host = config_.vncGatewayHost;
        if (config_.vncGatewayPort > 0) transportConfig.port = config_.vncGatewayPort;
    }
    if (transportConfig.serverName.empty() &&
        !vncNormalizeCertificateEndpoint(
            transportConfig.host, transportConfig.port,
            transportConfig.serverName)) {
        setState(ConnectionState::ERROR, "VNC transport endpoint 无效");
        clearSensitiveConfig();
        return;
    }
    if (!transport_.connect(transportConfig, error)) {
        if (stopRequested_.load(std::memory_order_acquire)) {
            setState(ConnectionState::DISCONNECTED, "VNC 连接已取消");
        } else if (networkGenerationInvalidated()) {
            setState(ConnectionState::RECONNECTING,
                     "VNC 网络已变化，等待重新解析端点");
        } else {
            setState(ConnectionState::ERROR, "VNC transport 连接失败: " + error);
        }
        clearSensitiveConfig();
        return;
    }
    if (!handshake(error)) {
        transport_.close();
        if (stopRequested_.load(std::memory_order_acquire)) {
            setState(ConnectionState::DISCONNECTED, "VNC 连接已取消");
        } else if (networkGenerationInvalidated()) {
            setState(ConnectionState::RECONNECTING,
                     "VNC 网络已变化，等待重新解析端点");
        } else {
            setState(ConnectionState::ERROR, "VNC RFB 握手失败: " + error);
        }
        clearSensitiveConfig();
        return;
    }
    VNC_DIAG_INFO(
                "[VNC-DIAG] handshake complete rfb=3.%{public}03d framebuffer=%{public}dx%{public}d firstTimeoutMs=%{public}d ioTimeoutMs=%{public}d",
                negotiatedMinor_, framebufferWidth_, framebufferHeight_,
                config_.vncFirstFrameTimeoutMs, ioTimeoutMs_);
    // The password is only needed for VNC authentication.  Do not retain it
    // for the lifetime of an otherwise long-lived framebuffer session.
    secureClear(config_.password);
    setState(ConnectionState::CONNECTED, "VNC 已连接");
    orderedInputFault_.store(false);
    if (!sendFramebufferUpdateRequest(false, error)) {
        if (networkGenerationInvalidated()) {
            setState(ConnectionState::RECONNECTING,
                     "VNC 网络已变化，等待重新解析端点");
        } else {
            setState(ConnectionState::ERROR, "VNC 首帧请求失败: " + error);
        }
        transport_.close();
        clearSensitiveConfig();
        return;
    }
    VNC_DIAG_INFO("[VNC-DIAG] initial framebuffer update request sent incremental=0 bytes=10");
    if (!receiveWithCaptureClock(error) && !stopRequested_.load(std::memory_order_acquire) &&
        !networkGenerationInvalidated()) {
        setState(ConnectionState::ERROR, "VNC 会话已结束: " + error);
    }
    transport_.close();
    if (stopRequested_.load(std::memory_order_acquire)) {
        setState(ConnectionState::DISCONNECTED, "VNC 连接已取消");
    } else if (networkGenerationInvalidated()) {
        setState(ConnectionState::RECONNECTING,
                 "VNC 网络已变化，等待重新解析端点");
    } else if (state() != ConnectionState::ERROR) {
        setState(ConnectionState::DISCONNECTED, "VNC 服务器已断开");
    }
    clearSensitiveConfig();
}

bool VncRfbEngine::networkGenerationInvalidated() const {
    return networkGeneration_ == 0 ||
        remotedesk::net::ProcessNetworkGenerationFence().shouldCancel(
            remotedesk::net::NetworkGenerationSnapshot {
                networkGeneration_, true});
}

void VncRfbEngine::releaseCallbacks() {
    std::lock_guard<std::mutex> lock(callbackMutex_);
    frameCallback_ = nullptr;
    stateCallback_ = nullptr;
    cursorCallback_ = nullptr;
#if defined(RDP_NATIVE_CALLBACK_TESTING)
    stopObserver_ = nullptr;
#endif
}

bool VncRfbEngine::handshake(std::string& error) {
    return negotiateVersion(error) && negotiateSecurity(error) && sendClientInit(error) &&
        initializeServer(error) &&
        sendPixelFormatAndEncodings(error);
}

bool VncRfbEngine::negotiateVersion(std::string& error) {
    std::array<uint8_t, 12> serverVersion = {0};
    if (!readBytes(serverVersion.data(), serverVersion.size(), config_.vncAuthTimeoutMs, error)) {
        return false;
    }
    const std::string version(reinterpret_cast<const char*>(serverVersion.data()), serverVersion.size());
    if (version.compare(0, 4, "RFB ") != 0 || version.compare(4, 3, "003") != 0 ||
        version[7] != '.' || version[11] != '\n') {
        error = "server banner is not an RFB version";
        return false;
    }
    for (size_t index = 8; index < 11; ++index) {
        if (!std::isdigit(static_cast<unsigned char>(version[index]))) {
            error = "server RFB version is malformed";
            return false;
        }
    }
    int minor = 0;
    try {
        minor = std::stoi(version.substr(8, 3));
    } catch (...) {
        error = "server RFB version is malformed";
        return false;
    }
    if (minor < 3) {
        error = "RFB versions older than 3.3 are not supported";
        return false;
    }
    negotiatedMinor_ = VncRfbProtocol::normalizeRfbMinor(minor);
    negotiated33_ = negotiatedMinor_ == 3;
    keepLocalCursorDuringBootstrap_.store(
        VncRfbProtocol::keepsLocalCursorDuringBootstrap(negotiatedMinor_),
        std::memory_order_release);
    char response[13] = {0};
    std::snprintf(response, sizeof(response), "RFB 003.%03d\n", negotiatedMinor_);
    return writeBytes(reinterpret_cast<const uint8_t*>(response), 12, error);
}

bool VncRfbEngine::negotiateSecurity(std::string& error) {
    std::vector<uint8_t> offered;
    if (negotiated33_) {
        uint32_t type = 0;
        if (!readU32(type, config_.vncAuthTimeoutMs, error)) return false;
        if (type == 0) {
            std::string reason;
            readReason(reason, error);
            error = reason.empty() ? "VNC server rejected the connection" : reason;
            return false;
        }
        if (type > 255) {
            error = "RFB 3.3 security type is outside the supported range";
            return false;
        }
        offered.push_back(static_cast<uint8_t>(type));
    } else {
        uint8_t count = 0;
        if (!readU8(count, config_.vncAuthTimeoutMs, error)) return false;
        if (count > kMaxSecurityTypes) {
            error = "VNC server offered too many security types";
            return false;
        }
        offered.resize(count);
        if (count > 0 && !readBytes(offered.data(), offered.size(), config_.vncAuthTimeoutMs, error)) return false;
        if (count == 0) {
            std::string reason;
            if (!readReason(reason, error)) return false;
            error = reason.empty() ? "VNC server offered no security type" : reason;
            return false;
        }
    }
    const bool allowNone = config_.vncTls || config_.vncSecurityPolicy != "secure_only";
    bool hasPassword = false;
    bool hasNone = false;
    for (uint8_t type : offered) {
        if (type == 2) hasPassword = true;
        if (type == 1) hasNone = true;
    }
    uint8_t selected = 0;
    if (hasPassword && !config_.password.empty()) selected = 2;
    else if (hasNone && allowNone) selected = 1;
    if (selected == 0) {
        error = hasPassword ? "VNC password is required or the security policy rejected None"
                            : "VNC server offered no supported security type";
        return false;
    }
    // RFB 3.3 sends exactly one 32-bit security type and has no client
    // security-selection write-back.  RFB 3.7/3.8 instead sends a one-byte
    // list count and requires the selected one-byte type.
    if (!negotiated33_ && !writeBytes(&selected, 1, error)) {
        return false;
    }
    if (selected == 2 && !authenticateVncPassword(error)) return false;
    if (!VncRfbProtocol::securityResultExpected(negotiatedMinor_, selected)) {
        return true;
    }
    uint32_t result = 0;
    if (!readU32(result, config_.vncAuthTimeoutMs, error)) return false;
    if (result != 0) {
        std::string reason;
        if (readReason(reason, error) && !reason.empty()) error = reason;
        else error = "VNC security authentication failed";
        return false;
    }
    return true;
}

bool VncRfbEngine::authenticateVncPassword(std::string& error) {
    std::array<uint8_t, 16> challenge = {0};
    if (!readBytes(challenge.data(), challenge.size(), config_.vncAuthTimeoutMs, error)) return false;
    uint8_t key[8] = {0};
    for (size_t index = 0; index < std::min<size_t>(8, config_.password.size()); ++index) {
        key[index] = reverseBits(static_cast<uint8_t>(config_.password[index]));
    }
    std::array<uint8_t, 16> response = {0};
    for (size_t offset = 0; offset < challenge.size(); offset += 8) {
        vncDesEncryptBlock(key, challenge.data() + offset, response.data() + offset);
    }
    return writeBytes(response.data(), response.size(), error);
}

bool VncRfbEngine::sendClientInit(std::string& error) {
    const uint8_t sharedFlag = VncRfbProtocol::clientInitSharedFlag();
    return writeBytes(&sharedFlag, sizeof(sharedFlag), error);
}

bool VncRfbEngine::initializeServer(std::string& error) {
    uint16_t width = 0;
    uint16_t height = 0;
    if (!readU16(width, config_.vncFirstFrameTimeoutMs, error) ||
        !readU16(height, config_.vncFirstFrameTimeoutMs, error)) return false;
    if (!VncDesktop::accepts(width, height)) {
        error = VncDesktop::sizeError(width, height);
        return false;
    }
    std::array<uint8_t, 16> pixelFormat = {0};
    if (!readBytes(pixelFormat.data(), pixelFormat.size(), config_.vncFirstFrameTimeoutMs, error)) return false;
    serverPixelFormat_.bitsPerPixel = pixelFormat[0];
    serverPixelFormat_.depth = pixelFormat[1];
    serverPixelFormat_.bigEndian = pixelFormat[2] != 0;
    serverPixelFormat_.trueColor = pixelFormat[3] != 0;
    serverPixelFormat_.redMax = static_cast<uint16_t>((pixelFormat[4] << 8) | pixelFormat[5]);
    serverPixelFormat_.greenMax = static_cast<uint16_t>((pixelFormat[6] << 8) | pixelFormat[7]);
    serverPixelFormat_.blueMax = static_cast<uint16_t>((pixelFormat[8] << 8) | pixelFormat[9]);
    serverPixelFormat_.redShift = pixelFormat[10];
    serverPixelFormat_.greenShift = pixelFormat[11];
    serverPixelFormat_.blueShift = pixelFormat[12];
    if (!serverPixelFormat_.trueColor ||
        (serverPixelFormat_.bitsPerPixel != 8 && serverPixelFormat_.bitsPerPixel != 16 &&
         serverPixelFormat_.bitsPerPixel != 32) ||
        serverPixelFormat_.redMax == 0 || serverPixelFormat_.greenMax == 0 ||
        serverPixelFormat_.blueMax == 0) {
        error = "VNC server pixel format is unsupported";
        return false;
    }
    uint32_t nameLength = 0;
    if (!readU32(nameLength, config_.vncFirstFrameTimeoutMs, error)) return false;
    if (nameLength > kMaxReasonBytes) {
        error = "VNC desktop name is too long";
        return false;
    }
    std::vector<uint8_t> name(nameLength);
    if (nameLength > 0 && !readBytes(name.data(), name.size(), config_.vncFirstFrameTimeoutMs, error)) return false;
    return resizeFramebuffer(width, height, error);
}

bool VncRfbEngine::sendPixelFormatAndEncodings(std::string& error) {
    const uint64_t desktopPixels = static_cast<uint64_t>(framebufferWidth_) *
        static_cast<uint64_t>(framebufferHeight_);
    const int colorDepth = VncRfbProtocol::effectiveTrueColorDepth(
        config_.vncColorDepth, config_.vncImageQualityPreset, desktopPixels,
        negotiatedMinor_);
    effectiveColorDepth_ = colorDepth;
    // SetPixelFormat message type 0 has three padding bytes before the 16-byte format.
    std::vector<uint8_t> setFormat = VncRfbProtocol::buildSetPixelFormat(colorDepth);
    if (!writeBytes(setFormat.data(), setFormat.size(), error)) return false;
    serverPixelFormat_.bitsPerPixel = setFormat[4];
    serverPixelFormat_.depth = setFormat[5];
    serverPixelFormat_.bigEndian = setFormat[6] != 0;
    serverPixelFormat_.trueColor = setFormat[7] != 0;
    serverPixelFormat_.redMax = static_cast<uint16_t>((setFormat[8] << 8) | setFormat[9]);
    serverPixelFormat_.greenMax = static_cast<uint16_t>((setFormat[10] << 8) | setFormat[11]);
    serverPixelFormat_.blueMax = static_cast<uint16_t>((setFormat[12] << 8) | setFormat[13]);
    serverPixelFormat_.redShift = setFormat[14];
    serverPixelFormat_.greenShift = setFormat[15];
    serverPixelFormat_.blueShift = setFormat[16];
    VNC_DIAG_INFO(
                "[VNC-DIAG] pixel format effectiveDepth=%{public}d requestedDepth=%{public}s quality=%{public}s rfbMinor=%{public}d framebuffer=%{public}dx%{public}d",
                colorDepth, config_.vncColorDepth.c_str(), config_.vncImageQualityPreset.c_str(),
                negotiatedMinor_, framebufferWidth_, framebufferHeight_);

    const std::vector<uint8_t> encodings =
        VncRfbProtocol::buildSetEncodings(config_.vncPreferredEncoding, !copyRectDisabled_);
    VNC_DIAG_INFO(
                "[VNC-DIAG] SetEncodings requested=%{public}s effectivePreference=%{public}s fallback=raw",
                config_.vncPreferredEncoding.c_str(),
                config_.vncPreferredEncoding == "raw" ? "raw" : "zrle");
    return writeBytes(encodings.data(), encodings.size(), error);
}

void VncRfbEngine::setRequestFps(int fps) {
    {
        std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
        requestFps_.store(fps, std::memory_order_relaxed);
    }
    requestWake_.notify_all();
}

uint64_t VncRfbEngine::captureDeadlineMs() const {
    // A dialog or another window can change far from the pointer. Resume the
    // whole selected screen immediately after a focus reply; applying the
    // background budget again delays those changes for an extra capture cycle.
    if (lastCaptureWasPointer_ && !pendingRequests_) return 0;
    auto due = lastFramebufferRequestAtMs_.load(std::memory_order_relaxed) +
        VncRfbProtocol::framebufferRequestIntervalMs(requestFps_.load(std::memory_order_relaxed));
    const auto now = nowMs();
    const auto input = std::max(lastVisualInputMs_.load(std::memory_order_relaxed),
                                lastPointerMotionMs_.load(std::memory_order_relaxed));
    if (!transport_.hasCaptureRelay() && input && now >= input && now - input < 2400 && now < slowCaptureUntilMs_.load() &&
        recentCaptureCostMs_ > 0) {
        // Leave roughly one service interval free for input on a saturated
        // serial server. The button + area packet bypasses this background
        // budget. Limit the tradeoff to the active interaction window.
        const auto interval = std::clamp(2 * recentCaptureCostMs_, 65, 140);
        due = std::max(due, lastRegularCaptureMs_ + static_cast<uint64_t>(interval));
        // A background capture due just after the first movement can beat a
        // following DOWN onto the socket and occupy the slow link. Start
        // this single service interval at the first hover after idle. Later
        // moves cannot prolong it, and a button edge releases it immediately.
        const auto approach = firstHoverAfterIdleMs_.load(std::memory_order_relaxed);
        if (approach > lastVisualInputMs_.load(std::memory_order_relaxed))
            due = std::max(due, approach + static_cast<uint64_t>(interval));
    }
    return due;
}

bool VncRfbEngine::writeCaptureLocked(bool incremental, std::string& error) {
    const auto r = requestRegion_;
    const auto packet = VncRfbProtocol::buildFramebufferUpdateRequest(incremental, r.w, r.h, r.x, r.y);
    if (!writeBytes(packet.data(), packet.size(), error)) return false;
    lastCaptureWasPointer_ = false;
    lastRegularCaptureMs_ = nowMs();
    ++requestSerial_;
    ++pendingRequests_;
    pendingFull_ = !incremental;
    needsFullRegion_ = false;
    captureArmed_ = false;
    lastFramebufferRequestAtMs_.store(nowMs(), std::memory_order_relaxed);
    requestWake_.notify_all();
    return true;
}

bool VncRfbEngine::sendFramebufferUpdateRequest(bool incremental, std::string& error,
                                                bool* pipelined, bool orderedFull) {
    if (pipelined) *pipelined = false;
    std::unique_lock<std::mutex> lock(framebufferRequestMutex_);
    if (!requestRegion_.valid()) return true;
    const bool probe = config_.vncMonitorRegions && requestRegion_.w == 1 && requestRegion_.h == 1;
    if (pipelined && (probe || needsFullRegion_ || monitorSwitchInputBlocked())) return true;
    if (needsFullRegion_) incremental = false;
    if (pendingRequests_ && !orderedFull && !needsFullRegion_ && (incremental || pendingFull_)) {
        if (pipelined) *pipelined = true;
        return true;
    }
    if (incremental && nowMs() < captureDeadlineMs()) {
        if (clockRunning_ && !probe && !monitorSwitchInputBlocked()) {
            armedRevision_ = regionRevision_;
            armedSerial_ = requestSerial_;
            captureArmed_ = true;
            requestWake_.notify_all();
            if (pipelined) *pipelined = true;
            return true;
        }
        // Discovery, ordered monitor handoffs and synchronous test streams.
        if (pipelined) return true;
        const uint64_t serial = requestSerial_;
        while (serial == requestSerial_ && !needsFullRegion_ && requestRegion_.valid()) {
            const auto now = nowMs(), due = captureDeadlineMs();
            if (stopRequested_.load()) { error = "VNC frame request cancelled"; return false; }
            if (now >= due) break;
            requestWake_.wait_for(lock, std::chrono::milliseconds(due - now));
        }
        if (serial != requestSerial_ || !requestRegion_.valid()) return true;
    }
    if (!writeCaptureLocked(incremental && !needsFullRegion_, error)) return false;
    if (pipelined) *pipelined = true;
    return true;
}

void VncRfbEngine::runCaptureClock() {
    std::unique_lock<std::mutex> lock(framebufferRequestMutex_);
    auto observedBytes = transport_.receivedBytes();
    auto lastProgress = nowMs();
    auto lastSample = lastProgress;
    bool reported = false;
    while (clockRunning_ && !stopRequested_.load()) {
        const auto sample = nowMs();
        if (sample - lastSample >= 500) {
            lastSample = sample;
            const auto bytes = transport_.receivedBytes();
            const auto header = updateHeaderMs_.load();
            const auto complete = lastCompleteUpdateMs_.load();
            const bool expected = header || (complete && lastVisualInputMs_.load() > complete);
            if (!expected || bytes != observedBytes) {
                observedBytes = bytes;
                lastProgress = sample;
                reported = false;
            } else if (!reported && sample - lastProgress >= 2000) {
                VNC_DIAG_WARN("[VNC-PROGRESS] request=%{public}llu revision=%{public}llu inUpdate=%{public}d headerMs=%{public}llu completeMs=%{public}llu received=%{public}llu waitMs=%{public}llu",
                    static_cast<unsigned long long>(requestSerial_), static_cast<unsigned long long>(regionRevision_),
                    header != 0, static_cast<unsigned long long>(header), static_cast<unsigned long long>(complete),
                    static_cast<unsigned long long>(bytes), static_cast<unsigned long long>(sample - lastProgress));
                reported = true;
            }
        }
        if (!captureArmed_) {
            requestWake_.wait_for(lock, std::chrono::milliseconds(500));
            continue;
        }
        if (armedRevision_ != regionRevision_ || armedSerial_ != requestSerial_ ||
            !requestRegion_.valid() || needsFullRegion_ || pendingRequests_ || monitorSwitchInputBlocked()) {
            captureArmed_ = false;
            continue;
        }
        const auto now = nowMs(), due = captureDeadlineMs();
        if (now < due) {
            requestWake_.wait_for(lock, std::chrono::milliseconds(due - now));
            continue;
        }
        std::string error;
        if (!writeCaptureLocked(true, error)) {
            // A write can have sent a partial packet. Wake the reader, which
            // owns teardown and publishes the terminal connection state.
            transport_.interrupt();
            return;
        }
    }
}

bool VncRfbEngine::receiveWithCaptureClock(std::string& error) {
    VisibleWorkerQosScope qos;
    {
        std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
        clockRunning_ = true;
        captureArmed_ = false;
    }
    std::thread clock;
    try {
        clock = std::thread(&VncRfbEngine::runCaptureClock, this);
    } catch (const std::system_error&) {
        std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
        clockRunning_ = false;
        error = "VNC capture worker unavailable";
        return false;
    }
    struct JoinClock {
        VncRfbEngine& engine;
        std::thread& thread;
        ~JoinClock() {
            engine.transport_.interrupt();
            {
                std::lock_guard<std::mutex> lock(engine.framebufferRequestMutex_);
                engine.clockRunning_ = false;
            }
            engine.requestWake_.notify_all();
            thread.join();
        }
    } join{*this, clock};
    return receiveLoop(error);
}

bool VncRfbEngine::receiveLoop(std::string& error) {
    bool firstMessage = true;
    bool retriedBootstrap = false;
    unsigned unansweredProbes = 0;
    auto lastUpdate = nowMs();
    uint64_t lastInputRepairMs = 0;
    uint64_t probeRegionRevision = 0;
    while (!stopRequested_.load(std::memory_order_acquire)) {
        uint8_t type = 0;
        // 首帧仍等待 firstFrameTimeoutMs；后续消息等待独立的空闲超时，
        // 避免服务器动画间隙停顿导致客户端长时间阻塞。
        int timeout = firstMessage ? config_.vncFirstFrameTimeoutMs : std::min(idleTimeoutMs_, 1000);
        if (awaitingCoalescedReply_) timeout = std::min(timeout, 80);
        uint64_t serialBeforeRead;
        {
            std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
            serialBeforeRead = requestSerial_;
        }
        if (!readU8(type, timeout, error)) {
            if (isTimeout(error)) {
                ++diagTimeouts_;
                if (diagTimeouts_ <= 4 || diagTimeouts_ % 10 == 0) {
                    VNC_DIAG_WARN(
                                "[VNC-DIAG] server message timeout count=%{public}llu firstMessage=%{public}d request=incremental",
                                static_cast<unsigned long long>(diagTimeouts_), firstMessage ? 1 : 0);
                }
                // An idle RFB desktop may legitimately keep an incremental
                // request pending forever. A non-incremental request, however,
                // asks for current pixels even when nothing has changed.
                error.clear();
                const bool retryBootstrap = firstMessage && !retriedBootstrap;
                if (retryBootstrap) retriedBootstrap = true;
                if (!awaitingCoalescedReply_ && !retryBootstrap) {
                    std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
                    const auto r = requestRegion_;
                    if (!r.valid() || probeRegionRevision != regionRevision_ ||
                        requestSerial_ != serialBeforeRead) {
                        probeRegionRevision = regionRevision_;
                        lastUpdate = nowMs();
                        unansweredProbes = 0;
                        continue;
                    }
                    // SetMonitor already has two ordered refreshes in flight.
                    // An extra pixel response cannot establish which screen is active.
                    if (monitorSwitchInputBlocked()) {
                        if (nowMs() - lastUpdate >= 7ULL * idleTimeoutMs_) {
                            error = "VNC peer did not confirm the monitor switch";
                            return false;
                        }
                        continue;
                    }
                    const auto now = nowMs();
                    // A click on a static page is legal. Resynchronise only once
                    // for an outstanding input at a complete message boundary.
                    if (!firstMessage && !unansweredProbes && !pendingFull_ &&
                        lastVisualInputMs_.load() > lastUpdate && now - lastUpdate >= 2000 &&
                        now - lastInputRepairMs >= 8000 && r.w > 1 && r.h > 1) {
                        if (!writeCaptureLocked(false, error)) return false;
                        lastInputRepairMs = now;
                        lastUpdate = now;
                        continue;
                    }
                    const uint64_t grace = unansweredProbes == 1 ? idleTimeoutMs_ : 3ULL * idleTimeoutMs_;
                    if (nowMs() - lastUpdate < grace) continue;
                    if (unansweredProbes >= 2) {
                        error = "VNC peer stopped responding to framebuffer refreshes";
                        return false;
                    }
                    // A one-pixel refresh costs little on a quiet desktop. For
                    // peers that ignore it, try the selected screen before failing.
                    const bool fullScreen = unansweredProbes == 1 || firstMessage;
                    const auto probe = VncRfbProtocol::buildFramebufferUpdateRequest(false,
                        fullScreen ? r.w : 1, fullScreen ? r.h : 1, r.x, r.y);
                    if (!writeBytes(probe.data(), probe.size(), error)) return false;
                    ++requestSerial_;
                    pendingRequests_ = 1;
                    pendingFull_ = fullScreen;
                    ++unansweredProbes;
                    lastUpdate = nowMs();
                    continue;
                }
                // Only overlapping full/partial requests need re-priming if
                // the server combined their replies into a single update.
                {
                    std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
                    if (serialBeforeRead == requestSerial_) {
                        pendingRequests_ = 0;
                        pendingFull_ = false;
                    }
                }
                awaitingCoalescedReply_ = false;
                if (!sendFramebufferUpdateRequest(true, error)) return false;
                continue;
            }
            VNC_DIAG_WARN("[VNC-DIAG] server message read failed error=%{public}s", error.c_str());
            return false;
        }
        firstMessage = false;
        ++diagServerMessages_;
        if (diagServerMessages_ <= 8 || diagServerMessages_ % 60 == 0) {
            VNC_DIAG_INFO(
                        "[VNC-DIAG] server message count=%{public}llu type=%{public}d",
                        static_cast<unsigned long long>(diagServerMessages_), static_cast<int>(type));
        }
        if (type == 0) {
            bool requestPipelined = false;
            const auto headerTime = nowMs();
            const auto initialBytes = transport_.receivedBytes();
            uint64_t requestedAt;
            {
                std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
                requestedAt = lastCaptureWasPointer_ ? 0 : lastRegularCaptureMs_;
            }
            updateHeaderMs_.store(headerTime);
            if (!receiveFramebufferUpdate(requestPipelined, error)) {
                if (isTimeout(error)) error = "E-VNC-FRAME-INCOMPLETE: timed out inside framebuffer update";
                return false;
            }
            const auto completeTime = nowMs();
            if (completeTime - headerTime >= 1000) {
                VNC_DIAG_WARN("[VNC-PROGRESS] complete headerMs=%{public}llu completedMs=%{public}llu readBytes=%{public}llu zrleUs=%{public}lld",
                    static_cast<unsigned long long>(headerTime), static_cast<unsigned long long>(completeTime),
                    static_cast<unsigned long long>(transport_.receivedBytes() - initialBytes),
                    static_cast<long long>(updateZrleDecodeUs_));
            }
            if (updatePixelBytes_ >= 8192 && requestedAt && completeTime - requestedAt >= 40 &&
                completeTime - requestedAt < 500) {
                std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
                const auto cost = static_cast<int>(completeTime - requestedAt);
                recentCaptureCostMs_ = recentCaptureCostMs_ ? (recentCaptureCostMs_ + cost) / 2 : cost;
                slowCaptureUntilMs_.store(completeTime + 1200, std::memory_order_relaxed);
            }
            lastCompleteUpdateMs_.store(completeTime);
            updateHeaderMs_.store(0);
            unansweredProbes = 0;
            lastUpdate = nowMs();
            {
                std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
                probeRegionRevision = regionRevision_;
            }
            if (!requestPipelined && !sendFramebufferUpdateRequest(true, error)) return false;
        } else if (type == 2) {
            // Bell: no payload.
        } else if (type == 3) {
            if (!receiveServerCutText(error)) return false;
        } else if (type == VncRfbProtocol::kUltraVncMonitorInfoMessage) {
            if (!receiveUltraVncMonitorInfo(error)) return false;
        } else {
            error = "unsupported VNC server message type";
            VNC_DIAG_WARN("[VNC-DIAG] unsupported server message type=%{public}d",
                        static_cast<int>(type));
            return false;
        }
    }
    return true;
}

bool VncRfbEngine::receiveFramebufferUpdate(bool& requestPipelined,
                                            std::string& error) {
    requestPipelined = false;
    updateStart_ = std::chrono::steady_clock::now();
    updateZrleDecodeUs_ = 0;
    updatePixelBytes_ = 0;
    updateCopyRects_ = 0;
    uint8_t updateHeader[3];
    if (!readBytes(updateHeader, sizeof(updateHeader), ioTimeoutMs_, error)) return false;
    const uint16_t count = static_cast<uint16_t>(updateHeader[1] << 8 | updateHeader[2]);
    {
        std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
        if (pendingRequests_) --pendingRequests_;
        if (!pendingRequests_) pendingFull_ = false;
        awaitingCoalescedReply_ = pendingRequests_ != 0;
    }
    const auto syncCopyRegion = [&]() {
        if (!config_.vncMonitorRegions) return;
        std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
        copyRegion_.select(requestRegion_, regionRevision_);
    };
    syncCopyRegion();
    bool missingSource = false;
    bool geometryReported = false;
    ++diagFramebufferUpdates_;
    if (diagFramebufferUpdates_ <= 8 || diagFramebufferUpdates_ % 60 == 0 ||
        count == 0 || count > kMaxUpdateRectangles) {
        VNC_DIAG_INFO(
                    "[VNC-DIAG] framebuffer update count=%{public}llu rectangles=%{public}u",
                    static_cast<unsigned long long>(diagFramebufferUpdates_), count);
    }
    // On a busy link a prefetched frame can sit ahead of the next button
    // event on a server that processes RFB requests serially.
    const auto receivedAt = nowMs();
    const auto lastInput = std::max(lastVisualInputMs_.load(std::memory_order_relaxed),
                                    lastPointerMotionMs_.load(std::memory_order_relaxed));
    const bool prefetch = transport_.hasCaptureRelay() || (largeTransfers_ < 3 &&
        (receivedAt >= slowCaptureUntilMs_.load(std::memory_order_relaxed) || lastInput == 0 ||
         (receivedAt >= lastInput && receivedAt - lastInput > 2400)));
    const auto pressedAt = lastVisualInputMs_.load(std::memory_order_relaxed);
    bool compactDue = presentedCompleteUpdate_ && pressedAt && receivedAt >= pressedAt &&
        receivedAt - pressedAt <= 250 && !transport_.hasCaptureRelay() && monitorCount() == 0 &&
        !copyRepairRequests_ && (!config_.vncMonitorRegions || copyRegion_.complete());
    bool dirty = false;
    bool fullFrame = false;
    bool hasPixelFrame = false;
    RawFrameDamage damage;
    int dirtyLeft = framebufferWidth_;
    int dirtyTop = framebufferHeight_;
    int dirtyRight = 0;
    int dirtyBottom = 0;
    int frameEncoding = -1;
    uint32_t processed = 0;
    // This numeric-only suffix is also consumed by the redacted JSONL exporter.
    // Reasons: 1=actual limit, 2=rectangle header, 3=payload, 4=encoding.
    const auto rejectUpdate = [&](int reason, int32_t encoding) -> bool {
        error += " [VNC-FBU reason=" + std::to_string(reason) +
            " advertised=" + std::to_string(count) +
            " processed=" + std::to_string(processed) +
            " encoding=" + std::to_string(encoding) + "]";
        VNC_DIAG_WARN("[VNC-DIAG] framebuffer update rejected update=%{public}llu reason=%{public}d advertised=%{public}u processed=%{public}u encoding=%{public}d",
            static_cast<unsigned long long>(diagFramebufferUpdates_), reason,
            count, processed, encoding);
        return false;
    };
    const auto markDirty = [&](int x, int y, int width, int height, bool full) -> void {
        if (full) {
            fullFrame = true;
            dirty = true;
            return;
        }
        if (fullFrame || width <= 0 || height <= 0) return;
        dirty = true;
        damage.add({x, y, width, height});
        dirtyLeft = std::min(dirtyLeft, x);
        dirtyTop = std::min(dirtyTop, y);
        dirtyRight = std::max(dirtyRight, x + width);
        dirtyBottom = std::max(dirtyBottom, y + height);
    };
    for (uint32_t index = 0; index < count; ++index) {
        uint8_t header[12];
        if (!readBytes(header, sizeof(header), ioTimeoutMs_, error)) return rejectUpdate(2, 0);
        const auto coordinate = [&](int offset) { return (header[offset] << 8) | header[offset + 1]; };
        const int x = coordinate(0), y = coordinate(2), width = coordinate(4), height = coordinate(6);
        uint32_t wireEncoding;
        std::memcpy(&wireEncoding, header + 8, sizeof(wireEncoding));
        const int32_t encoding = static_cast<int32_t>(ntohl(wireEncoding));
        if (diagFramebufferUpdates_ <= 8 || diagFramebufferUpdates_ % 60 == 0) {
            VNC_DIAG_INFO(
                        "[VNC-DIAG] rectangle update=%{public}llu index=%{public}u x=%{public}u y=%{public}u width=%{public}u height=%{public}u encoding=%{public}d",
                        static_cast<unsigned long long>(diagFramebufferUpdates_), index,
                        x, y, width, height, encoding);
        }
        // LastRect makes the advertised count an upper bound (often 65535).
        // Count actual work instead, and allow the terminator after exactly
        // 4096 rectangles without reading another rectangle's pixel payload.
        if (encoding == VncRfbProtocol::kLastRectEncoding) break;
        if (processed >= kMaxUpdateRectangles) {
            error = "VNC update contains too many rectangles";
            return rejectUpdate(1, encoding);
        }
        if (geometryReported) syncCopyRegion();
        if (encoding == VncRfbProtocol::kRawEncoding) {
            if (prefetch && !requestPipelined && !geometryReported && !copyRepairRequests_ && !missingSource &&
                validRectangle(x, y, width, height) && static_cast<int64_t>(width) * height >= 8192 &&
                !sendFramebufferUpdateRequest(true, error, &requestPipelined)) return false;
            if (!receiveRawRectangle(x, y, width, height, error)) return rejectUpdate(3, encoding);
            updatePixelBytes_ += static_cast<int64_t>(width) * height * (serverPixelFormat_.bitsPerPixel / 8);
            hasPixelFrame = true;
            markDirty(x, y, width, height, false);
            if (frameEncoding != VncRfbProtocol::kZrleEncoding) {
                frameEncoding = VncRfbProtocol::kRawEncoding;
            }
        } else if (encoding == VncRfbProtocol::kCopyRectEncoding) {
            if (!receiveCopyRectangle(x, y, width, height, missingSource, error)) return rejectUpdate(3, encoding);
            ++updateCopyRects_;
            // Scroll updates often start with a move and finish with a new
            // strip. Start the existing paced capture while that strip arrives.
            if (prefetch && index + 1 < count && !requestPipelined && !missingSource && !geometryReported &&
                !copyRepairRequests_ && !copyRectDisabled_ &&
                (!config_.vncMonitorRegions || copyRegion_.overlaps(x, y, width, height)) &&
                !sendFramebufferUpdateRequest(true, error, &requestPipelined)) return false;
            hasPixelFrame = true;
            markDirty(x, y, width, height, false);
            if (frameEncoding < 0) {
                frameEncoding = VncRfbProtocol::kCopyRectEncoding;
            }
        } else if (encoding == VncRfbProtocol::kZrleEncoding) {
            if (!receiveZrleRectangle(x, y, width, height,
                                      prefetch && !requestPipelined && !missingSource && !copyRepairRequests_ && !geometryReported,
                                      requestPipelined, error)) return rejectUpdate(3, encoding);
            hasPixelFrame = true;
            markDirty(x, y, width, height, false);
            frameEncoding = VncRfbProtocol::kZrleEncoding;
        } else if (encoding == VncCursorProtocol::kEncoding) {
            if (!receiveCursorRectangle(x, y, width, height, error)) return rejectUpdate(3, encoding);
        } else if (encoding == VncRfbProtocol::kExtendedDesktopSizeEncoding) {
            geometryReported = true;
            uint8_t header[4];
            if (!readBytes(header, sizeof(header), ioTimeoutMs_, error)) return rejectUpdate(3, encoding);
            std::string layout;
            std::vector<VncMonitorRegion> regions;
            bool usable = header[0] >= 1 && header[0] <= 8;
            for (unsigned i = 0; i < header[0]; ++i) {
                uint8_t rec[16];
                if (!readBytes(rec, sizeof(rec), ioTimeoutMs_, error)) return rejectUpdate(3, encoding);
                auto u16 = [&](int n) { return (rec[n] << 8) | rec[n+1]; };
                int sx = u16(4), sy = u16(6), sw = u16(8), sh = u16(10);
                usable = usable && sw > 0 && sh > 0 && sx + sw <= width && sy + sh <= height;
                if (usable) {
                    for (const auto& prior : regions) {
                        if (sx < prior.x + prior.w && prior.x < sx + sw &&
                            sy < prior.y + prior.h && prior.y < sy + sh) usable = false;
                    }
                }
                if (usable) {
                    regions.push_back({width, height, sx, sy, sw, sh});
                    if (!layout.empty()) layout += ";";
                    layout += std::to_string(sx) + "," + std::to_string(sy) + "," +
                        std::to_string(sw) + "," + std::to_string(sh);
                }
            }
            if (x == 1 && y != 0) { ++processed; continue; } // Failed SetDesktopSize response.
            if (width != framebufferWidth_ || height != framebufferHeight_) {
                if (!resizeFramebuffer(width, height, error)) return rejectUpdate(3, encoding);
                markDirty(0, 0, width, height, true);
            }
            std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
            screenLayout_ = usable ? layout : "";
            reportedRegions_.clear();
            if (usable && regions.size() > 1) reportedRegions_.swap(regions);
            if (config_.vncMonitorRegions && requestRegion_.valid() && !reportedRegions_.empty() &&
                std::find(reportedRegions_.begin(), reportedRegions_.end(), requestRegion_) == reportedRegions_.end()) {
                ++regionRevision_;
                requestRegion_ = {width, height, 0, 0, 1, 1};
                needsFullRegion_ = true;
            }
        } else if (encoding == VncRfbProtocol::kDesktopSizeEncoding) {
            geometryReported = true;
            if (!receiveDesktopSize(width, height, error)) return rejectUpdate(3, encoding);
            markDirty(0, 0, framebufferWidth_, framebufferHeight_, true);
        } else {
            error = "VNC server selected an unsupported framebuffer encoding";
            return rejectUpdate(4, encoding);
        }
        if (config_.vncMonitorRegions &&
            (encoding == VncRfbProtocol::kRawEncoding || encoding == VncRfbProtocol::kZrleEncoding)) {
            try {
                copyRegion_.mark(x, y, width, height);
            } catch (const std::bad_alloc&) {
                error = "VNC selected screen validity allocation failed";
                return rejectUpdate(3, encoding);
            }
        }
        // A pressed button can change a compact menu or a status field while
        // unrelated rectangles are still in transit. Publish a complete
        // decoded rectangle only on an established screen. The final frame
        // still applies the entire update, including overlaps and copy moves.
        if (compactDue && index > 0 && index + 1 < count && updatePixelBytes_ >= 32 * 1024 &&
            !geometryReported && !missingSource && !fullFrame && !monitorSwitchInputBlocked() &&
            (encoding == VncRfbProtocol::kRawEncoding || encoding == VncRfbProtocol::kZrleEncoding) &&
            static_cast<int64_t>(width) * height <= 64 * 1024 && nowMs() - receivedAt >= 24) {
            bool stable = true;
            if (config_.vncMonitorRegions) {
                std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
                stable = !needsFullRegion_ && copyRegion_.matchesRevision(regionRevision_) &&
                    copyRegion_.complete() && requestRegion_.valid();
            }
            if (stable) {
                compactDue = false;
                emitFrame(x, y, width, height);
            }
        }
        ++processed;
    }
    if (config_.vncMonitorRegions && !geometryReported) {
        std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
        if (!copyRegion_.matchesRevision(regionRevision_)) return true;
    }
    if (geometryReported && requestPipelined) {
        // A DesktopSize later in this same update can invalidate an early
        // incremental request. Let the receive loop issue the required full
        // refresh using the new selection after the geometry callback.
        std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
        if (needsFullRegion_) requestPipelined = false;
    }
    if (missingSource) {
        if (!copyRectDisabled_) {
            const auto encodings = VncRfbProtocol::buildSetEncodings(config_.vncPreferredEncoding, false);
            if (!writeBytes(encodings.data(), encodings.size(), error)) return false;
            copyRectDisabled_ = true;
        }
        // One incremental response may already be in flight when we withdraw
        // CopyRect. A second full request supersedes it. A peer still sending
        // unusable copies after both requests cannot rebuild this screen.
        if (copyRepairRequests_ >= 2) {
            error = "VNC server did not refresh the selected screen after CopyRect recovery";
            return false;
        }
        ++copyRepairRequests_;
        if (!sendFramebufferUpdateRequest(false, error, nullptr, true)) return false;
        requestPipelined = true;
        return true; // Keep the last good texture until the replacement pixels arrive.
    }
    if (copyRepairRequests_) {
        if (copyRegion_.complete()) {
            copyRepairRequests_ = 0;
            markDirty(0, 0, framebufferWidth_, framebufferHeight_, true);
        } else if (!geometryReported) {
            return true;
        }
    }
    if (!transport_.hasCaptureRelay()) {
        // Consecutive long payloads mean the link is spending a significant
        // fraction of each update carrying old pixels. Do not put another
        // full capture in front of a button simply because the pointer was idle.
        const auto finished = nowMs();
        const auto transfer = finished - receivedAt;
        const bool costly = updatePixelBytes_ >= 32768 && transfer >= 16 &&
            !geometryReported && !monitorSwitchInputBlocked();
        largeTransfers_ = costly ? std::min(3U, largeTransfers_ + 1) : 0;
    }
    // Raw, CopyRect and LastRect groups can also overlap the next network
    // round trip with presentation. Geometry notifications must reach the UI
    // first so it can select the proper screen before the next request.
    if (hasPixelFrame && !geometryReported && !requestPipelined &&
        !sendFramebufferUpdateRequest(true, error, &requestPipelined)) return false;
    // Commit the complete group, including every change in a prefix that
    // may already have been shown during a slow interactive update.
    if (dirty) {
        if (frameEncoding >= 0) {
            effectiveEncoding_ = frameEncoding;
        }
        if (fullFrame) {
            emitFrame(-1, -1, framebufferWidth_, framebufferHeight_);
        } else if (dirtyRight > dirtyLeft && dirtyBottom > dirtyTop) {
            emitFrame(dirtyLeft, dirtyTop, dirtyRight - dirtyLeft, dirtyBottom - dirtyTop, &damage);
        }
        if (hasPixelFrame && !geometryReported) presentedCompleteUpdate_ = true;
    }
    // UltraVNC does not send a separate acknowledgement for SetMonitor. The
    // client sends a baseline full update request before SetMonitor and a
    // second full request after it. A pixel FBU in phase 1 only drains the
    // baseline/queued data; only a later pixel FBU in phase 2 can confirm.
    // Empty, cursor-only and LastRect-only groups never confirm.
    if (hasPixelFrame && pendingMonitor_.load(std::memory_order_acquire) >= 0) {
        const int phase = monitorSwitchFencePhase_.load(std::memory_order_acquire);
        if (phase == 1) {
            monitorSwitchFencePhase_.store(2, std::memory_order_release);
        } else if (phase == 2) {
            const int confirmed = pendingMonitor_.exchange(-1, std::memory_order_acq_rel);
            monitorSwitchFencePhase_.store(0, std::memory_order_release);
            currentMonitor_.store(confirmed, std::memory_order_release);
            monitorSwitchInputBlocked_.store(false, std::memory_order_release);
            std::lock_guard<std::mutex> lock(monitorSwitchMutex_);
            monitorSwitchLastResult_ = "confirmed";
        }
    }
    return true;
}

bool VncRfbEngine::receiveRawRectangle(int x, int y, int width, int height, std::string& error) {
    if (!validRectangle(x, y, width, height)) {
        error = "VNC Raw rectangle is outside the framebuffer";
        return false;
    }
    const size_t bytesPerPixel = serverPixelFormat_.bitsPerPixel / 8;
    // A server may send all monitors as one Raw rectangle. Read complete rows
    // in bounded strips instead of allocating a second full desktop.
    std::array<uint8_t, 64 * 1024> raw;
    size_t rowBytes = 0;
    if (!checkedPixelBytes(width, 1, bytesPerPixel, rowBytes) || rowBytes > raw.size()) {
        error = "VNC Raw row size is invalid";
        return false;
    }
    const auto& fmt = serverPixelFormat_;
    const bool bgrx = bytesPerPixel == 4 && !fmt.bigEndian &&
        fmt.redMax == 255 && fmt.greenMax == 255 && fmt.blueMax == 255 &&
        fmt.redShift == 16 && fmt.greenShift == 8 && fmt.blueShift == 0;
    const int stripRows = static_cast<int>(raw.size() / rowBytes);
    for (int top = 0; top < height; top += stripRows) {
        const int rows = std::min(stripRows, height - top);
        if (!readBytes(raw.data(), rows * rowBytes, ioTimeoutMs_, error)) return false;
        for (int row = 0; row < rows; ++row) {
            const uint8_t* src = raw.data() + row * rowBytes;
            uint8_t* dst = framebuffer_.data() +
                (static_cast<size_t>(y + top + row) * framebufferWidth_ + x) * 4;
            // The negotiated clear profile already has the framebuffer byte
            // order. Normalize only the padding channel to opaque alpha.
            if (bgrx) {
                for (int column = 0; column < width; ++column, src += 4, dst += 4) {
                    std::memcpy(dst, src, 3);
                    dst[3] = 255;
                }
                continue;
            }
            for (int column = 0; column < width; ++column, src += bytesPerPixel, dst += 4) {
                const uint32_t pixel = decodePixel(src);
                dst[0] = static_cast<uint8_t>(pixel);
                dst[1] = static_cast<uint8_t>(pixel >> 8);
                dst[2] = static_cast<uint8_t>(pixel >> 16);
                dst[3] = 0xFF;
            }
        }
    }
    return true;
}

bool VncRfbEngine::receiveCopyRectangle(int x, int y, int width, int height, bool& missingSource, std::string& error) {
    if (!validRectangle(x, y, width, height)) {
        error = "VNC CopyRect destination is outside the framebuffer";
        return false;
    }
    uint16_t sourceX = 0, sourceY = 0;
    if (!readU16(sourceX, ioTimeoutMs_, error) || !readU16(sourceY, ioTimeoutMs_, error) ||
        !validRectangle(sourceX, sourceY, width, height)) {
        error = "VNC CopyRect source is outside the framebuffer";
        return false;
    }
    if (config_.vncMonitorRegions) {
        if (!copyRegion_.overlaps(x, y, width, height)) return true;
        const auto& screen = copyRegion_.region();
        const int left = std::max(x, screen.x), top = std::max(y, screen.y);
        width = std::min(x + width, screen.x + screen.w) - left;
        height = std::min(y + height, screen.y + screen.h) - top;
        sourceX += left - x;
        sourceY += top - y;
        x = left;
        y = top;
        if (!copyRegion_.containsPixels(sourceX, sourceY, width, height)) {
            missingSource = true;
            copyRegion_.invalidate();
            return true;
        }
        // Only authenticated, already-current source pixels can initialize the destination.
        try {
            copyRegion_.mark(x, y, width, height);
        } catch (const std::bad_alloc&) {
            error = "VNC selected screen validity allocation failed";
            return false;
        }
    }
    // Rows can overlap in either direction within the same framebuffer.
    const size_t rowBytes = static_cast<size_t>(width) * 4;
    for (int n = 0; n < height; ++n) {
        const int row = y > sourceY ? height - 1 - n : n;
        const size_t source = (static_cast<size_t>(sourceY + row) * framebufferWidth_ + sourceX) * 4;
        const size_t destination = (static_cast<size_t>(y + row) * framebufferWidth_ + x) * 4;
        std::memmove(framebuffer_.data() + destination, framebuffer_.data() + source, rowBytes);
    }
    return true;
}

bool VncRfbEngine::receiveZrleRectangle(int x, int y, int width, int height,
                                        bool pipelineNextRequest,
                                        bool& requestPipelined,
                                        std::string& error) {
#if VNC_DIAGNOSTICS_ENABLED
    const uint64_t zrleStartMs = nowMs();
#endif
    if (!validRectangle(x, y, width, height)) {
        error = "VNC ZRLE rectangle is outside the framebuffer";
        return false;
    }
    uint32_t compressedLength = 0;
    if (!readU32(compressedLength, ioTimeoutMs_, error)) {
        return false;
    }
    size_t maxDecodedBytes = 0;
    if (!VncRfbProtocol::maxZrleDecodedBytes(
            width, height, serverPixelFormat_, maxDecodedBytes)) {
        error = "VNC ZRLE decompressed bound is invalid";
        return false;
    }
    maxDecodedBytes = std::min(maxDecodedBytes, kMaxZrleDecodedBytes);
    const size_t rectangleCompressedLimit =
        std::min(kMaxZrleCompressedBytes, maxDecodedBytes + 64U * 1024U);
    if (compressedLength == 0 || compressedLength > rectangleCompressedLimit) {
        error = "VNC ZRLE compressed length exceeds the rectangle-safe limit";
        return false;
    }
    // Ordinary RFB can spend several display intervals receiving one
    // rectangle. Inflate a TLS-record-sized piece while later bytes arrive.
    // Keep the rectangle's flush marker together, even at a block boundary.
    constexpr size_t blockBytes = 16 * 1024;
    const size_t capacity = transport_.hasCaptureRelay() ? compressedLength : blockBytes + 3;
    try {
        zrleCompressedBuffer_.resize(std::min<size_t>(compressedLength, capacity));
    } catch (const std::bad_alloc&) {
        error = "VNC ZRLE compressed allocation failed";
        return false;
    }
    // Overlap the next capture with this payload and the remaining rectangles.
    // The caller grants at most one incremental request per update group.
    if (pipelineNextRequest && !sendFramebufferUpdateRequest(true, error, &requestPipelined))
        return false;
    using Clock = std::chrono::steady_clock;
    size_t decodedSize = 0;
    auto inflateTime = Clock::duration::zero();
    size_t remaining = compressedLength;
    while (remaining) {
        const bool last = remaining <= zrleCompressedBuffer_.size();
        const size_t count = last ? remaining : blockBytes;
        if (!readBytes(zrleCompressedBuffer_.data(), count, ioTimeoutMs_, error)) return false;
        const auto start = Clock::now();
        if (!zrleInflater_.appendRectanglePart(zrleCompressedBuffer_.data(), count, maxDecodedBytes,
                                               zrleDecodedBuffer_, decodedSize, last, error)) return false;
        inflateTime += Clock::now() - start;
        remaining -= count;
    }
    updatePixelBytes_ += compressedLength;
    const auto tilesStart = Clock::now();
    const size_t destinationOffset =
        (static_cast<size_t>(y) * static_cast<size_t>(framebufferWidth_) +
         static_cast<size_t>(x)) * 4U;
    if (!VncRfbProtocol::decodeZrleTilesToBgra(
            serverPixelFormat_, width, height,
            zrleDecodedBuffer_.data(), decodedSize,
            framebuffer_.data() + destinationOffset,
            framebuffer_.size() - destinationOffset,
            static_cast<size_t>(framebufferWidth_) * 4U, error)) {
        return false;
    }
    const auto tileTime = Clock::now() - tilesStart;
    updateZrleDecodeUs_ += std::chrono::duration_cast<std::chrono::microseconds>(inflateTime + tileTime).count();
#if VNC_DIAGNOSTICS_ENABLED
    if (width * height > 100000 && (diagFramebufferUpdates_ <= 8 || diagFramebufferUpdates_ % 60 == 0)) {
        const auto totalMs = nowMs() - zrleStartMs;
        const auto inflateMs = std::chrono::duration_cast<std::chrono::milliseconds>(inflateTime).count();
        const auto tileMs = std::chrono::duration_cast<std::chrono::milliseconds>(tileTime).count();
        VNC_DIAG_INFO(
                    "[VNC-DIAG] ZRLE timing rect=%{public}dx%{public}d compressed=%{public}u readMs=%{public}llu inflateMs=%{public}llu directTilesMs=%{public}llu pipelined=%{public}d totalMs=%{public}llu",
                    width, height, compressedLength,
                    static_cast<unsigned long long>(totalMs - std::min<uint64_t>(totalMs, inflateMs + tileMs)),
                    static_cast<unsigned long long>(inflateMs),
                    static_cast<unsigned long long>(tileMs),
                    requestPipelined ? 1 : 0,
                    static_cast<unsigned long long>(nowMs() - zrleStartMs));
    }
#endif
    return true;
}

bool VncRfbEngine::receiveCursorRectangle(int hotX, int hotY, int width, int height,
                                          std::string& error) {
    size_t payloadBytes = 0;
    if (width == 0 && height == 0) {
        payloadBytes = 0;
    } else {
        if (width <= 0 || height <= 0 ||
            width > VncCursorProtocol::kMaxDimension ||
            height > VncCursorProtocol::kMaxDimension) {
            error = "VNC cursor dimensions exceed the safe limit";
            return false;
        }
        const size_t bytesPerPixel =
            static_cast<size_t>(serverPixelFormat_.bitsPerPixel / 8);
        size_t pixelBytes = 0;
        size_t maskBytes = 0;
        if (!checkedPixelBytes(width, height, bytesPerPixel, pixelBytes) ||
            !checkedPixelBytes((width + 7) / 8, height, 1, maskBytes) ||
            pixelBytes > std::numeric_limits<size_t>::max() - maskBytes) {
            error = "VNC cursor payload size overflows";
            return false;
        }
        payloadBytes = pixelBytes + maskBytes;
    }
    std::vector<uint8_t> payload(payloadBytes);
    if (payloadBytes > 0 &&
        !readBytes(payload.data(), payload.size(), ioTimeoutMs_, error)) {
        return false;
    }
    VncCursorProtocol::DecodedCursor cursor;
    if (!VncCursorProtocol::decodePayload(
            serverPixelFormat_, hotX, hotY, width, height,
            payloadBytes > 0 ? payload.data() : nullptr, payloadBytes,
            cursor, error)) {
        return false;
    }
    CursorCallback callback;
    {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        callback = cursorCallback_;
    }
    if (callback) {
        callback(cursor);
    }
    return true;
}

bool VncRfbEngine::receiveDesktopSize(int width, int height, std::string& error) {
    if (!resizeFramebuffer(width, height, error)) return false;
    return true;
}

bool VncRfbEngine::receiveServerCutText(std::string& error) {
    uint8_t padding[3] = {0};
    uint32_t length = 0;
    if (!readBytes(padding, sizeof(padding), ioTimeoutMs_, error) ||
        !readU32(length, ioTimeoutMs_, error)) return false;
    if (length > kMaxClipboardBytes) {
        error = "VNC clipboard payload exceeds the safe limit";
        return false;
    }
    std::string text(length, '\0');
    if (length > 0 && !readBytes(reinterpret_cast<uint8_t*>(text.data()), text.size(), ioTimeoutMs_, error)) {
        return false;
    }
    if (config_.vncClipboardEnabled) {
        std::lock_guard<std::mutex> lock(clipboardMutex_);
        clipboardText_ = std::move(text);
        ++clipboardSequence_;
        clipboardReady_.store(true, std::memory_order_release);
    }
    return true;
}

bool VncRfbEngine::receiveUltraVncMonitorInfo(std::string& error) {
    uint8_t payload[3] = {0};
    if (!readBytes(payload, sizeof(payload), idleTimeoutMs_, error)) return false;
    uint8_t count = 0;
    if (!VncRfbProtocol::parseUltraVncMonitorInfo(payload, sizeof(payload), count)) {
        error = "UltraVNC monitor-info payload is malformed";
        return false;
    }
    monitorCount_.store(static_cast<int>(count), std::memory_order_release);
    const int current = currentMonitor_.load(std::memory_order_acquire);
    if (count == 0) {
        currentMonitor_.store(-1, std::memory_order_release);
    } else if (current < 0 || current >= static_cast<int>(count)) {
        currentMonitor_.store(0, std::memory_order_release);
    }
    VNC_DIAG_INFO("[VNC-DIAG] UltraVNC monitor catalog count=%{public}d", count);
    return true;
}

bool VncRfbEngine::readReason(std::string& reason, std::string& error) {
    uint32_t length = 0;
    if (!readU32(length, config_.vncAuthTimeoutMs, error)) return false;
    if (length > kMaxReasonBytes) {
        error = "VNC failure reason is too long";
        return false;
    }
    reason.assign(length, '\0');
    if (length > 0 && !readBytes(reinterpret_cast<uint8_t*>(reason.data()), reason.size(),
                                  config_.vncAuthTimeoutMs, error)) return false;
    return true;
}

bool VncRfbEngine::readU8(uint8_t& value, int timeoutMs, std::string& error) {
    return readBytes(&value, 1, timeoutMs, error);
}

bool VncRfbEngine::readU16(uint16_t& value, int timeoutMs, std::string& error) {
    uint8_t bytes[2] = {0};
    if (!readBytes(bytes, sizeof(bytes), timeoutMs, error)) return false;
    value = static_cast<uint16_t>((bytes[0] << 8) | bytes[1]);
    return true;
}

bool VncRfbEngine::readU32(uint32_t& value, int timeoutMs, std::string& error) {
    uint8_t bytes[4] = {0};
    if (!readBytes(bytes, sizeof(bytes), timeoutMs, error)) return false;
    value = (static_cast<uint32_t>(bytes[0]) << 24) |
            (static_cast<uint32_t>(bytes[1]) << 16) |
            (static_cast<uint32_t>(bytes[2]) << 8) | bytes[3];
    return true;
}

bool VncRfbEngine::readI32(int32_t& value, int timeoutMs, std::string& error) {
    uint32_t raw = 0;
    if (!readU32(raw, timeoutMs, error)) return false;
    value = static_cast<int32_t>(raw);
    return true;
}

bool VncRfbEngine::readBytes(uint8_t* data, size_t size, int timeoutMs, std::string& error) {
    return transport_.readExact(data, size, timeoutMs, error);
}

bool VncRfbEngine::writeBytes(const uint8_t* data, size_t size, std::string& error) {
    std::lock_guard<std::mutex> lock(writeMutex_);
    return transport_.writeAll(data, size, error);
}

bool VncRfbEngine::writeU16(uint16_t value, std::string& error) {
    const uint8_t bytes[2] = {static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
    return writeBytes(bytes, sizeof(bytes), error);
}

bool VncRfbEngine::writeU32(uint32_t value, std::string& error) {
    const uint8_t bytes[4] = {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16),
                              static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
    return writeBytes(bytes, sizeof(bytes), error);
}

bool VncRfbEngine::writeI32(int32_t value, std::string& error) {
    return writeU32(static_cast<uint32_t>(value), error);
}

void VncRfbEngine::emitFrame(int dirtyX, int dirtyY, int dirtyWidth, int dirtyHeight,
                             const RawFrameDamage* damage) {
    VideoFrameCallback callback;
    {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        callback = frameCallback_;
    }
    if (!callback || framebuffer_.empty()) {
        VNC_DIAG_WARN("[VNC-DIAG] frame emission skipped callback=%{public}d framebufferBytes=%{public}zu",
                    callback ? 1 : 0, framebuffer_.size());
        return;
    }
    VideoFrame frame;
    frame.data = framebuffer_.data();
    frame.size = framebuffer_.size();
    frame.width = framebufferWidth_;
    frame.height = framebufferHeight_;
    frame.codec = CodecType::RAW_BGRA;
    frame.timestamp = nowMs();
    frame.isKeyFrame = dirtyX < 0;
    frame.display = 0;
    frame.stride = framebufferWidth_ * 4;
    frame.rawDamage = damage;
    frame.vncMonitorFence = monitorCount() > 0;
    frame.vncUpdateUs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - updateStart_).count();
    frame.vncZrleDecodeUs = updateZrleDecodeUs_;
    frame.vncPixelPayloadBytes = updatePixelBytes_;
    frame.vncCopyRects = updateCopyRects_;
    const auto header = updateHeaderMs_.load();
    const auto previous = lastCompleteUpdateMs_.load();
    frame.vncHeaderWaitMs = previous && header >= previous ? static_cast<int64_t>(header - previous) : -1;
    frame.dirtyX = dirtyX;
    frame.dirtyY = dirtyY;
    frame.dirtyWidth = dirtyWidth;
    frame.dirtyHeight = dirtyHeight;
    frame.colorDepth = effectiveColorDepth_;
    frame.sourceEncoding = effectiveEncoding_;
    ++diagFrames_;
    if (diagFrames_ <= 8 || diagFrames_ % 60 == 0) {
        VNC_DIAG_INFO(
                    "[VNC-DIAG] frame emitted count=%{public}llu size=%{public}zu framebuffer=%{public}dx%{public}d dirty=%{public}d,%{public}d %{public}dx%{public}d",
                    static_cast<unsigned long long>(diagFrames_), frame.size, frame.width, frame.height,
                    frame.dirtyX, frame.dirtyY, frame.dirtyWidth, frame.dirtyHeight);
    }
    callback(frame);
}

bool VncRfbEngine::validRectangle(int x, int y, int width, int height) const {
    if (x < 0 || y < 0 || width <= 0 || height <= 0) return false;
    if (x > framebufferWidth_ || y > framebufferHeight_) return false;
    return width <= framebufferWidth_ - x && height <= framebufferHeight_ - y;
}

bool VncRfbEngine::resizeFramebuffer(int width, int height, std::string& error) {
    presentedCompleteUpdate_ = false;
    size_t bytes = 0;
    if (!VncDesktop::accepts(width, height) ||
        !checkedPixelBytes(width, height, 4, bytes)) {
        error = VncDesktop::sizeError(width, height);
        return false;
    }
    try {
        framebuffer_.assign(bytes, 0);
    } catch (const std::bad_alloc&) {
        error = "VNC framebuffer allocation failed";
        return false;
    }
    {
        std::scoped_lock lock(framebufferRequestMutex_, inputMutex_);
        ++regionRevision_;
        // Apple can announce DesktopSize when the login window hands over to
        // the desktop, even if both use the same coordinate space. The pixels
        // were cleared above. Preserve the selected screen and its known layout.
        if (width != framebufferWidth_ || height != framebufferHeight_) {
            screenLayout_.clear();
            reportedRegions_.clear();
            framebufferWidth_ = width;
            framebufferHeight_ = height;
            // A legacy RFB server may expose several screens as a small or tall
            // desktop as well. Discover geometry without fetching its panorama.
            const bool probe = config_.vncMonitorRegions;
            requestRegion_ = {width, height, 0, 0, probe ? 1 : width, probe ? 1 : height};
        }
        needsFullRegion_ = true;
    }
    return true;
}

uint32_t VncRfbEngine::decodePixel(const uint8_t* data) const {
    if (data == nullptr) return 0;
    const size_t bytes = serverPixelFormat_.bitsPerPixel / 8;
    uint32_t value = 0;
    if (serverPixelFormat_.bigEndian) {
        for (size_t index = 0; index < bytes; ++index) value = (value << 8) | data[index];
    } else {
        for (size_t index = 0; index < bytes; ++index) {
            value |= static_cast<uint32_t>(data[index]) << (index * 8);
        }
    }
    const uint32_t red = (value >> serverPixelFormat_.redShift) & serverPixelFormat_.redMax;
    const uint32_t green = (value >> serverPixelFormat_.greenShift) & serverPixelFormat_.greenMax;
    const uint32_t blue = (value >> serverPixelFormat_.blueShift) & serverPixelFormat_.blueMax;
    const uint32_t r = red * 255 / serverPixelFormat_.redMax;
    const uint32_t g = green * 255 / serverPixelFormat_.greenMax;
    const uint32_t b = blue * 255 / serverPixelFormat_.blueMax;
    return b | (g << 8) | (r << 16) | 0xFF000000;
}

void VncRfbEngine::sendKey(uint32_t keyCode, bool pressed) {
    if (config_.vncViewOnly || state() != ConnectionState::CONNECTED ||
        monitorSwitchInputBlocked()) return;
    const uint32_t keySym = keySymForHarmonyCode(keyCode);
    if (keySym == 0) return;
    const uint8_t packet[8] = {4, static_cast<uint8_t>(pressed ? 1 : 0), 0, 0,
                               static_cast<uint8_t>(keySym >> 24), static_cast<uint8_t>(keySym >> 16),
                               static_cast<uint8_t>(keySym >> 8), static_cast<uint8_t>(keySym)};
    std::string error;
    if (!writeBytes(packet, sizeof(packet), error)) {
        VNC_DIAG_WARN("[VNC-DIAG] RFB KeyEvent write failed: %{public}s", error.c_str());
    } else if (pressed) {
        lastVisualInputMs_.store(nowMs());
    }
}

void VncRfbEngine::sendMouse(int x, int y, MouseButton button, bool pressed) {
    if (config_.vncViewOnly || state() != ConnectionState::CONNECTED ||
        monitorSwitchInputBlocked()) return;
    const auto now = nowMs();
    std::unique_lock<std::mutex> captureLock(framebufferRequestMutex_, std::defer_lock);
    std::unique_lock<std::mutex> inputLock(inputMutex_, std::defer_lock);
    const bool relay = transport_.hasCaptureRelay();
    if (static_cast<int>(button) >= 0 && pressed &&
        (relay || now < slowCaptureUntilMs_.load(std::memory_order_relaxed))) {
        std::lock(captureLock, inputLock);
    } else {
        inputLock.lock();
    }
    x = std::max(0, std::min(x, std::max(0, framebufferWidth_ - 1)));
    y = std::max(0, std::min(y, std::max(0, framebufferHeight_ - 1)));
    if (static_cast<int>(button) >= 0) {
        const int bit = static_cast<int>(button) == 0 ? 1 :
                        (static_cast<int>(button) == 1 ? 2 :
                         (static_cast<int>(button) == 2 ? 4 : 0));
        if (bit == 0) return;
        if (pressed) buttonMask_ |= bit;
        else buttonMask_ &= ~bit;
    }
    const uint8_t packet[6] = {5, static_cast<uint8_t>(buttonMask_),
                               static_cast<uint8_t>(x >> 8), static_cast<uint8_t>(x),
                               static_cast<uint8_t>(y >> 8), static_cast<uint8_t>(y)};
    std::string error;
    if (captureLock.owns_lock()) {
        const auto r = requestRegion_;
        if (clockRunning_ && !needsFullRegion_ && !pendingFull_ && pendingRequests_ <= 1 &&
            !lastCaptureWasPointer_ && now - lastPointerRequestMs_ >= 150 &&
            !monitorSwitchInputBlocked() && r.valid() && x >= r.x && x < r.x + r.w &&
            y >= r.y && y < r.y + r.h && (r.w > 384 || r.h > 128)) {
            // An input can change a menu, a different window, or another part of
            // the selected screen. Ask for incremental damage across that screen
            // in the same write as the button edge.
            auto interaction = VncRfbProtocol::buildFramebufferUpdateRequest(true, r.w, r.h, r.x, r.y);
            interaction.insert(interaction.begin(), packet, packet + sizeof(packet));
            if (!writeBytes(interaction.data(), interaction.size(), error)) {
                transport_.interrupt(); // A prefix of either RFB message may have been sent.
                return;
            }
            ++requestSerial_;
            ++pendingRequests_;
            captureArmed_ = false;
            lastCaptureWasPointer_ = true;
            lastPointerRequestMs_ = now;
            lastFramebufferRequestAtMs_.store(now, std::memory_order_relaxed);
            lastVisualInputMs_.store(now);
            requestWake_.notify_all();
            return;
        }
    }
    if (!writeBytes(packet, sizeof(packet), error)) {
        VNC_DIAG_WARN("[VNC-DIAG] RFB PointerEvent write failed: %{public}s", error.c_str());
    } else if (pressed || buttonMask_) {
        lastVisualInputMs_.store(nowMs());
    } else if (static_cast<int>(button) < 0) {
        const auto moved = nowMs();
        const auto previous = lastPointerMotionMs_.exchange(moved, std::memory_order_relaxed);
        const auto active = std::max(previous, lastVisualInputMs_.load(std::memory_order_relaxed));
        if (!relay && moved >= active && moved - active >= 300) {
            firstHoverAfterIdleMs_.store(moved, std::memory_order_relaxed);
            requestWake_.notify_all();
        }
    }
}

void VncRfbEngine::sendMouseWheel(int x, int y, int delta) {
    if (config_.vncViewOnly || state() != ConnectionState::CONNECTED || delta == 0 ||
        monitorSwitchInputBlocked()) return;
    std::lock_guard<std::mutex> lock(inputMutex_);
    // Keep a logical wheel burst contiguous on the RFB stream and pay for one
    // socket/TLS write instead of up to 128 tiny writes.  This also prevents a
    // pipelined framebuffer request from landing between wheel down/up pairs.
    const std::vector<uint8_t> packets = VncRfbProtocol::buildPointerWheelBurst(
        buttonMask_, x, y, delta, framebufferWidth_, framebufferHeight_);
    std::string error;
    if (!packets.empty() && !writeBytes(packets.data(), packets.size(), error)) {
        VNC_DIAG_WARN("[VNC-DIAG] RFB wheel burst write failed: %{public}s", error.c_str());
    } else if (!packets.empty()) {
        lastVisualInputMs_.store(nowMs());
    }
}

void VncRfbEngine::sendText(const std::string& text) {
    (void)sendTextAccepted(text);
}

bool VncRfbEngine::sendTextAccepted(const std::string& text) {
    if (text.empty() || !VncRfbProtocol::canSendTextInput(
        config_.vncViewOnly, config_.vncClipboardEnabled,
        state() == ConnectionState::CONNECTED) || monitorSwitchInputBlocked() || orderedInputFault_.load()) {
        return false;
    }
    std::vector<uint8_t> packet;
    std::string error;
    if (!VncRfbProtocol::buildTextKeyEvents(text, packet, error)) {
        VNC_DIAG_WARN("[VNC-DIAG] text input rejected: %{public}s", error.c_str());
        return false;
    }
    if (!packet.empty()) {
        if (writeBytes(packet.data(), packet.size(), error)) {
            lastVisualInputMs_.store(nowMs());
            return true;
        }
        // A failed TCP write may have delivered a prefix. Never replay on this transport.
        orderedInputFault_.store(true);
    }
    return false;
}

bool VncRfbEngine::sendKeyEvents(const std::vector<RemoteKeyEvent>& events) {
    if (events.empty() || events.size() > 32 || config_.vncViewOnly ||
        state() != ConnectionState::CONNECTED || monitorSwitchInputBlocked() || orderedInputFault_.load()) return false;
    std::vector<uint8_t> packet;
    for (const auto& event : events) {
        const uint32_t sym = keySymForHarmonyCode(event.keyCode);
        if (sym == 0) return false;
        const uint8_t key[8] = {4, static_cast<uint8_t>(event.pressed ? 1 : 0), 0, 0,
            static_cast<uint8_t>(sym >> 24), static_cast<uint8_t>(sym >> 16), static_cast<uint8_t>(sym >> 8), static_cast<uint8_t>(sym)};
        packet.insert(packet.end(), key, key + 8);
    }
    std::string error;
    if (writeBytes(packet.data(), packet.size(), error)) {
        lastVisualInputMs_.store(nowMs());
        return true;
    }
    orderedInputFault_.store(true); return false;
}

bool VncRfbEngine::sendClipboard(const uint8_t* data, uint32_t len) {
    if ((data == nullptr && len != 0) || len > 65536 ||
        config_.vncViewOnly || !config_.vncClipboardEnabled ||
        state() != ConnectionState::CONNECTED || monitorSwitchInputBlocked()) return false;
    std::vector<uint8_t> packet;
    packet.reserve(8 + len);
    packet.push_back(6); // ClientCutText
    packet.push_back(0);
    packet.push_back(0);
    packet.push_back(0);
    appendU32(packet, len);
    if (len != 0) packet.insert(packet.end(), data, data + len);
    std::string error;
    return writeBytes(packet.data(), packet.size(), error);
}

ClipboardSnapshot VncRfbEngine::clipboardSnapshot() const {
    std::lock_guard<std::mutex> lock(clipboardMutex_);
    ClipboardSnapshot snapshot;
    snapshot.sequence = clipboardSequence_;
    snapshot.kind = clipboardText_.empty() ? "none" : "text";
    snapshot.text = clipboardText_;
    snapshot.ready = clipboardSequence_ != 0;
    return snapshot;
}

std::string VncRfbEngine::clipboardText() const {
    std::lock_guard<std::mutex> lock(clipboardMutex_);
    return clipboardText_;
}

bool VncRfbEngine::clipboardReady() const {
    return clipboardReady_.load(std::memory_order_acquire);
}

bool VncRfbEngine::setMonitorRegion(const VncMonitorRegion& region, bool visible, bool refresh) {
    if (!config_.vncMonitorRegions || state() != ConnectionState::CONNECTED) return false;
    {
        std::lock_guard<std::mutex> lock(framebufferRequestMutex_);
        if (!region.valid() || !region.matches(framebufferWidth_, framebufferHeight_)) return false;
        const bool probe = region.x == 0 && region.y == 0 && region.w == 1 && region.h == 1;
        if (visible && !probe && !reportedRegions_.empty() &&
            std::find(reportedRegions_.begin(), reportedRegions_.end(), region) == reportedRegions_.end()) return false;
        VncMonitorRegion next = visible ? region : VncMonitorRegion{};
        if (requestRegion_ == next && !refresh) return true;
        ++regionRevision_;
        requestRegion_ = next;
        requestWake_.notify_all();
        needsFullRegion_ = true;
    }
    if (visible) requestFrameRefresh();
    return true;
}

void VncRfbEngine::requestFrameRefresh() {
    if (state() != ConnectionState::CONNECTED) return;
    std::string error;
    sendFramebufferUpdateRequest(false, error);
}

int VncRfbEngine::monitorCount() const {
    return monitorCount_.load(std::memory_order_acquire);
}

int VncRfbEngine::currentMonitor() const {
    return currentMonitor_.load(std::memory_order_acquire);
}

int VncRfbEngine::pendingMonitor() const {
    return pendingMonitor_.load(std::memory_order_acquire);
}

uint64_t VncRfbEngine::monitorSwitchGeneration() const {
    return monitorSwitchGeneration_.load(std::memory_order_acquire);
}

bool VncRfbEngine::monitorSwitchInputBlocked() const {
    return monitorSwitchInputBlocked_.load(std::memory_order_acquire);
}

std::string VncRfbEngine::monitorSwitchLastResult() const {
    std::lock_guard<std::mutex> lock(monitorSwitchMutex_);
    return monitorSwitchLastResult_;
}

bool VncRfbEngine::requestMonitorSwitch(int monitor) {
    if (monitor < 0 || monitor > 255 || state() != ConnectionState::CONNECTED ||
        (monitorSwitchInputBlocked() && monitor != pendingMonitor())) {
        return false;
    }
    const int count = monitorCount();
    if (count <= 0 || monitor >= count) {
        return false;
    }
    const std::vector<uint8_t> packet = VncRfbProtocol::buildUltraVncSetMonitor(
        static_cast<uint8_t>(monitor));
    std::string error;
    const uint64_t generation = monitorSwitchGeneration_.fetch_add(
        1, std::memory_order_acq_rel) + 1;
    {
        std::lock_guard<std::mutex> lock(inputMutex_);
        // Release any held buttons before changing the server's active
        // monitor so coordinates from the old framebuffer cannot leak.
        buttonMask_ = 0;
    }
    pendingMonitor_.store(monitor, std::memory_order_release);
    monitorSwitchInputBlocked_.store(true, std::memory_order_release);
    monitorSwitchFencePhase_.store(1, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(monitorSwitchMutex_);
        monitorSwitchLastResult_ = "requested";
    }
    // Establish an ordered baseline request before SetMonitor. The receive
    // loop drains its response in phase 1, so queued old-monitor pixels cannot
    // directly confirm the new target.
    if (!sendFramebufferUpdateRequest(false, error, nullptr, true) ||
        !writeBytes(packet.data(), packet.size(), error)) {
        pendingMonitor_.store(-1, std::memory_order_release);
        monitorSwitchInputBlocked_.store(false, std::memory_order_release);
        monitorSwitchFencePhase_.store(0, std::memory_order_release);
        std::lock_guard<std::mutex> lock(monitorSwitchMutex_);
        monitorSwitchLastResult_ = "rejected";
        VNC_DIAG_WARN("[VNC-DIAG] UltraVNC monitor switch failed: %{public}s", error.c_str());
        return false;
    }
    if (!sendFramebufferUpdateRequest(false, error, nullptr, true)) {
        pendingMonitor_.store(-1, std::memory_order_release);
        monitorSwitchInputBlocked_.store(false, std::memory_order_release);
        monitorSwitchFencePhase_.store(0, std::memory_order_release);
        std::lock_guard<std::mutex> lock(monitorSwitchMutex_);
        monitorSwitchLastResult_ = "rejected";
        return false;
    }
    VNC_DIAG_INFO("[VNC-DIAG] UltraVNC monitor switch requested monitor=%{public}d generation=%{public}llu",
                  monitor, static_cast<unsigned long long>(generation));
    return true;
}

#if defined(RDP_NATIVE_CALLBACK_TESTING)
bool VncRfbEngine::initializeUpdateStreamForTesting(int socketFd, int width, int height) {
    transport_.adoptConnectedSocketForTesting(socketFd, networkGeneration_);
    ioTimeoutMs_ = 100;
    idleTimeoutMs_ = 100;
    std::string error;
    return resizeFramebuffer(width, height, error);
}

bool VncRfbEngine::receiveUpdateForTesting(bool& requestPipelined, std::string& error) {
    return receiveFramebufferUpdate(requestPipelined, error);
}

void VncRfbEngine::armMonitorSwitchForTesting(int monitor, int fencePhase) {
    pendingMonitor_.store(monitor, std::memory_order_release);
    monitorSwitchInputBlocked_.store(true, std::memory_order_release);
    monitorSwitchFencePhase_.store(fencePhase, std::memory_order_release);
}

bool VncRfbEngine::invokeFrameCallbackForTesting(const VideoFrame& frame) {
    if (frame.data == nullptr || frame.size == 0 || frame.width <= 0 ||
        frame.height <= 0) {
        return false;
    }
    framebuffer_.assign(frame.data, frame.data + frame.size);
    framebufferWidth_ = frame.width;
    framebufferHeight_ = frame.height;
    effectiveColorDepth_ = frame.colorDepth;
    effectiveEncoding_ = VncRfbProtocol::kRawEncoding;
    updateStart_ = std::chrono::steady_clock::now();
    emitFrame(frame.dirtyX, frame.dirtyY, frame.dirtyWidth, frame.dirtyHeight);
    return true;
}

int VncRfbEngine::startWorkerForTesting(std::function<void()> callback) {
    if (!callback || worker_.joinable()) return -1;
    {
        std::lock_guard<std::mutex> lock(workerStateMutex_);
        workerDone_ = false;
    }
    try {
        worker_ = std::thread([this, callback = std::move(callback)]() mutable {
            struct TestWorkerDone {
                VncRfbEngine* engine;
                ~TestWorkerDone() {
                    {
                        std::lock_guard<std::mutex> lock(engine->workerStateMutex_);
                        engine->workerDone_ = true;
                    }
                    engine->workerStateCv_.notify_all();
                }
            } done {this};
            struct TestCallbackRelease {
                VncRfbEngine* engine;
                ~TestCallbackRelease() { engine->releaseCallbacks(); }
            } release {this};
            callback();
        });
    } catch (const std::exception&) {
        {
            std::lock_guard<std::mutex> lock(workerStateMutex_);
            workerDone_ = true;
        }
        workerStateCv_.notify_all();
        return -12;
    }
    return 0;
}

void VncRfbEngine::setStopObserverForTesting(std::function<void()> observer) {
    std::lock_guard<std::mutex> lock(callbackMutex_);
    stopObserver_ = std::move(observer);
}
#endif

uint32_t VncRfbEngine::keySymForHarmonyCode(uint32_t keyCode) {
    // HarmonyOS KeyCode values used by RemoteDesktop.ets. The mapper lives in
    // native VNC code so RDP scancodes and RustDesk private codes never leak
    // into the VNC protocol.
    // Second media code set (KEYCODE_NEXT/PLAYPAUSE/PREVIOUS/STOPCD) → media keys.
    if (keyCode == 2629) keyCode = 12;
    else if (keyCode == 2630) keyCode = 10;
    else if (keyCode == 2631) keyCode = 13;
    else if (keyCode == 2632) keyCode = 11;
    if (keyCode >= 2000 && keyCode <= 2009) return '0' + (keyCode - 2000);
    if (keyCode >= 2017 && keyCode <= 2042) return 'a' + (keyCode - 2017);
    if (keyCode >= 2090 && keyCode <= 2101) return 0xFFBE + (keyCode - 2090);
    if (keyCode >= 2816 && keyCode <= 2827) return 0xFFCA + (keyCode - 2816);
    if (keyCode >= 2103 && keyCode <= 2112) return 0xFFB0 + (keyCode - 2103);
    switch (keyCode) {
        case 10: return 0x1008FF14; // XF86AudioPlay
        case 11: return 0x1008FF15; // XF86AudioStop
        case 22: return 0x1008FF12; // XF86AudioMute
        case 12: return 0x1008FF17; // XF86AudioNext
        case 13: return 0x1008FF16; // XF86AudioPrev
        case 16: return 0x1008FF13; // XF86AudioRaiseVolume
        case 17: return 0x1008FF11; // XF86AudioLowerVolume
        case 2045: return 0xFFE9; // Alt left
        case 2046: return 0xFFEA; // Alt right
        case 2047: return 0xFFE1; // Shift left
        case 2048: return 0xFFE2; // Shift right
        case 2049: return 0xFF09;
        case 2050: return 0x20;
        case 2054: return 0xFF0D;
        case 2055: return 0xFF08;
        case 2067: return 0xFF67;
        case 2068: return 0xFF55;
        case 2069: return 0xFF56;
        case 2070: return 0xFF1B;
        case 2071: return 0xFFFF;
        case 2072: return 0xFFE3;
        case 2073: return 0xFFE4;
        case 2074: return 0xFFE5;
        case 2075: return 0xFF14;
        case 2076: return 0xFFEB;
        case 2077: return 0xFFEC;
        case 2081: return 0xFF50;
        case 2082: return 0xFF57;
        case 2083: return 0xFF63;
        case 2102: return 0xFF7F;
        case 2079: return 0xFF61; // Print Screen / SysRq
        case 2080: return 0xFF13; // Pause / Break
        case 2113: return 0xFFAF; // Keypad divide
        case 2114: return 0xFFAA; // Keypad multiply
        case 2115: return 0xFFAD; // Keypad subtract
        case 2116: return 0xFFAB; // Keypad add
        case 2117: return 0xFFAE; // Keypad decimal
        case 2118: return 0xFFAC; // Keypad separator/comma
        case 2119: return 0xFF8D; // Keypad enter
        case 2120: return 0xFFBD; // Keypad equals
        case 2121: return '('; // Keypad left parenthesis (X11 has no KP_ keysym for it)
        case 2122: return ')'; // Keypad right parenthesis
        // ISO / JIS / Korean keys.
        case 2601: return 0xFF2A; // Zenkaku_Hankaku
        case 2602: return '<';    // ISO 102nd key (US-ISO less-than position)
        case 2603: return '\\';   // JIS Ro (backslash/underscore key)
        case 2606: return 0xFF23; // Henkan
        case 2607: return 0xFF27; // Hiragana_Katakana
        case 2608: return 0xFF22; // Muhenkan
        case 2613: return 0xFF31; // Hangul
        case 2614: return 0xFF34; // Hangul_Hanja
        case 2615: return '\\';  // Yen key: backslash in the X jp layout and on Japanese Windows
        case 2078: return 0;      // Fn is a local layer selector, not an RFB key
        case 2012: return 0xFF52;
        case 2013: return 0xFF54;
        case 2014: return 0xFF51;
        case 2015: return 0xFF53;
        case 2043: return ',';
        case 2044: return '.';
        case 2056: return '`';
        case 2057: return '-';
        case 2058: return '=';
        case 2059: return '[';
        case 2060: return ']';
        case 2061: return '\\';
        case 2062: return ';';
        case 2063: return '\'';
        case 2064: return '/';
        case 2065: return '@';
        case 2066: return '+';
        case 0x10039: return 0xFFE5;
        // Printable keysyms (ASCII/Latin-1/0x01000000+) arrive pre-resolved from ArkTS.
        // An unmapped Harmony key code (2000-2999) or a control character is not a
        // keysym: sending it typed private-use or Arabic characters on the remote.
        default:
            if (keyCode >= 2000 && keyCode < 3000) return 0;
            if (keyCode < 0x20) return 0;
            return keyCode <= 0x10FFFF || (keyCode >= 0x01000000 && keyCode <= 0x0110FFFF) ? keyCode : 0;
    }
}

#if defined(RDP_NATIVE_CALLBACK_TESTING)
void VncRfbEngine::emitStateForTesting(
    ConnectionState state, const std::string& message) {
    setState(state, message);
}

uint32_t VncRfbEngine::keySymForHarmonyCodeForTesting(uint32_t keyCode) {
    return keySymForHarmonyCode(keyCode);
}
#endif

uint8_t VncRfbEngine::reverseBits(uint8_t value) {
    value = static_cast<uint8_t>(((value & 0xF0) >> 4) | ((value & 0x0F) << 4));
    value = static_cast<uint8_t>(((value & 0xCC) >> 2) | ((value & 0x33) << 2));
    return static_cast<uint8_t>(((value & 0xAA) >> 1) | ((value & 0x55) << 1));
}

bool VncRfbEngine::isTimeout(const std::string& error) {
    return error.find("timed out") != std::string::npos ||
        error.find("E-VNC-CERT-TLS-TIMEOUT") != std::string::npos;
}

void VncRfbEngine::setState(ConnectionState state, const std::string& message) {
    {
        std::lock_guard<std::mutex> lock(stateMessageMutex_);
        // A poll that observes ERROR must already be able to read its reason,
        // even while the external state callback is delayed or reentrant.
        lastStateMessage_ = message;
        state_.store(state, std::memory_order_release);
    }
    StateCallback callback;
    {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        callback = stateCallback_;
    }
    if (callback) callback(state, message);
}

void VncRfbEngine::clearSensitiveConfig() {
    secureClear(config_.password);
    secureClear(config_.privateKeyPem);
    secureClear(config_.privateKeyPassphrase);
    secureClear(config_.vncExpectedCertificateFingerprintSha256);
}
