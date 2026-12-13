#pragma once

#include "vnc_monitor_frames.h"
#include "render/visible_worker_qos.h"
#include "vnc_texture_frame.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

// One authoritative selected-screen snapshot and one display image. Network
// updates modify the snapshot even while EGL owns the display image. Bytes
// outside the accumulated damage already match the previous presentation.
class VncFramePresenter {
public:
    struct Ticket {
        VncScreenPresentation::Selection selection;
        uint64_t number = 0;
        uint64_t changedBytes = 0;
        bool redraw = false;
    };
    using Sink = std::function<void(const VideoFrame&, const Ticket&)>;

    explicit VncFramePresenter(Sink sink) : state_(std::make_shared<State>()),
        worker_([state = state_, sink = std::move(sink)] { display(*state, sink); }) {}
    ~VncFramePresenter() { stop(); }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->closed = true;
        }
        state_->wake.notify_one();
        if (!worker_.joinable()) return;
        if (worker_.get_id() == std::this_thread::get_id()) worker_.detach();
        else worker_.join();
    }

    // Retry a failed swap only while this exact frame is current. A surface
    // attachment requests an immediate replay of the latest selected screen.
    void requestRedraw(uint64_t failedTicket = 0) {
        State& s = *state_;
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.closed || !s.ticket.number || (failedTicket && failedTicket != s.ticket.number)) return;
        const auto delay = failedTicket ? std::chrono::milliseconds(32 << std::min(5U, s.retryCount))
                                        : std::chrono::milliseconds(0);
        s.retryCount = failedTicket ? std::min(5U, s.retryCount+1) : 0;
        const auto due = std::chrono::steady_clock::now() + delay;
        if (!s.replay || due < s.replayAt) s.replayAt = due;
        s.replay = true;
        s.wake.notify_one();
    }

    bool submit(const VideoFrame& frame, const Ticket& ticket) {
        if (!vncFrameHasPixels(frame)) return false;
        const RawDamageRect screen{0, 0, frame.width, frame.height};
        RawFrameDamage reported;
        if (frame.dirtyX < 0) reported.add(screen);
        else if (frame.rawDamage) reported = *frame.rawDamage;
        else reported.add({frame.dirtyX, frame.dirtyY, frame.dirtyWidth, frame.dirtyHeight});
        if (!reported.size()) return false;
        for (auto r : reported) if (!r.inside(frame.width, frame.height)) return false;

        State& s = *state_;
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.closed || ticket.number <= s.ticket.number ||
            ticket.selection.revision < s.ticket.selection.revision ||
            frame.vncConnectionSerial < s.frame.vncConnectionSerial) return false;
        const bool reset = frame.width != s.frame.width || frame.height != s.frame.height ||
            frame.vncConnectionSerial != s.frame.vncConnectionSerial ||
            ticket.selection.revision != s.ticket.selection.revision;
        const int pitch = frame.width * 4;
        const auto& latest = s.snapshotBehind ? s.displayPixels : s.snapshot;
        bool dense = false;
        if (!reset && frame.dirtyX >= 0 && reported.size() == 1 && reported.bounds().area() == screen.area()) {
            dense = broadlyChanging(frame, latest);
        }
        if (reset || frame.dirtyX < 0 || dense) {
            try {
                s.snapshot.resize(static_cast<size_t>(pitch) * frame.height);
            } catch (const std::bad_alloc&) {
                return false;
            }
            copyRect(screen, frame.data, frame.stride, s.snapshot.data(), pitch);
            s.damage = {};
            s.full = true;
            s.snapshotBehind = false;
            s.swapOnDisplay = dense;

        } else {
            if (s.snapshotBehind) {
                // Both buffers have identical dimensions after a dense swap.
                std::memcpy(s.snapshot.data(), s.displayPixels.data(), s.snapshot.size());
                s.snapshotBehind = false;
            }
            for (auto r : reported) accumulate(s, frame, pitch, r);
        }
        s.frame = frame;
        s.frame.data = nullptr;
        s.frame.rawDamage = nullptr;
        s.ticket = ticket;
        s.retryCount = 0;
        s.ready = true;
        s.wake.notify_one();
        return true;
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable wake;
        std::vector<uint8_t> snapshot, displayPixels;
        bool swapOnDisplay = false, snapshotBehind = false;
        VideoFrame frame;
        Ticket ticket;
        RawFrameDamage damage;
        bool ready = false, full = false, closed = false, replay = false;
        unsigned retryCount = 0;
        std::chrono::steady_clock::time_point replayAt{};
    };

    static void copyRect(RawDamageRect r, const uint8_t* source, int stride,
                         uint8_t* target, int pitch) {
        const auto bytes = static_cast<size_t>(r.w) * 4;
        if (bytes == static_cast<size_t>(stride) && stride == pitch) {
            std::memcpy(target + size_t(r.y)*pitch, source + size_t(r.y)*stride, bytes*r.h);
            return;
        }
        for (int y = r.y; y < r.y+r.h; ++y) {
            std::memcpy(target + size_t(y)*pitch + r.x*4, source + size_t(y)*stride + r.x*4, bytes);
        }
    }

    static bool broadlyChanging(const VideoFrame& frame, const std::vector<uint8_t>& previous) {
        // A conservative full upload is cheaper than thousands of comparisons
        // during video or window motion. Samples choose cost only, never decide
        // that pixels may be skipped.
        for (int y : {0, frame.height/2, frame.height-1}) {
            for (int x : {0, frame.width/2, frame.width-1}) {
                if (std::memcmp(frame.data + size_t(y)*frame.stride + x*4,
                    previous.data() + (size_t(y)*frame.width+x)*4, 4) == 0) return false;
            }
        }
        return true;
    }

    static void accumulate(State& s, const VideoFrame& frame, int pitch, RawDamageRect r) {
        if (r.area() < 128*1024) {
            copyRect(r, frame.data, frame.stride, s.snapshot.data(), pitch);
            s.damage.add(r);
            return;
        }
        // A Mac may report a window-sized rectangle for a scrolling text
        // column. Compare once in row strips and copy only changed spans.
        for (int y = r.y; y < r.y+r.h; y += 32) {
            for (int x = r.x; x < r.x+r.w; x += 128) {
                const int end = std::min(y+32, r.y+r.h);
                const int width = std::min(128, r.x+r.w-x);
                int first = end, last = y;
                for (int row = y; row < end; ++row) {
                    auto* dst = s.snapshot.data() + size_t(row)*pitch + x*4;
                    const auto* src = frame.data + size_t(row)*frame.stride + x*4;
                    if (std::memcmp(dst, src, width*4) == 0) continue;
                    std::memcpy(dst, src, width*4);
                    first = std::min(first, row);
                    last = row;
                }
                if (first <= last) s.damage.add({x, first, width, last-first+1});
            }
        }
    }

    static void display(State& s, const Sink& sink) {
        VisibleWorkerQosScope qos;
        auto& pixels = s.displayPixels;
        std::unique_lock<std::mutex> lock(s.mutex);
        for (;;) {
            s.wake.wait(lock, [&] { return s.ready || s.replay || s.closed; });
            if (s.closed) return;
            if (!s.ready && std::chrono::steady_clock::now() < s.replayAt) {
                const auto due = s.replayAt;
                s.wake.wait_until(lock, due);
                continue;
            }
            auto frame = s.frame;
            auto ticket = s.ticket;
            ticket.redraw = s.replay;
            s.replay = false;
            const auto damage = s.damage;
            const int pitch = frame.width * 4;
            const RawDamageRect screen{0, 0, frame.width, frame.height};
            try {
                pixels.resize(s.snapshot.size());
            } catch (const std::bad_alloc&) {
                // The snapshot remains authoritative; retry on the next update.
                s.ready = false;
                s.full = true;
                continue;
            }
            if (s.swapOnDisplay) {
                pixels.swap(s.snapshot);
                s.snapshotBehind = true;
                s.swapOnDisplay = false;
            } else if (s.full) copyRect(screen, s.snapshot.data(), pitch, pixels.data(), pitch);
            else for (auto r : damage) copyRect(r, s.snapshot.data(), pitch, pixels.data(), pitch);
            // A replay without a new network update reuses displayPixels in
            // place. Rebuild the GPU texture even if that frame had no damage.
            const bool uploadFull = s.full || ticket.redraw;
            const auto bounds = uploadFull ? screen : damage.bounds();
            frame.dirtyX = uploadFull ? -1 : bounds.x;
            frame.dirtyY = uploadFull ? -1 : bounds.y;
            frame.dirtyWidth = bounds.w;
            frame.dirtyHeight = bounds.h;
            frame.rawDamage = uploadFull ? nullptr : &damage;
            frame.data = pixels.data();
            frame.stride = pitch;
            frame.size = pixels.size();
            s.full = s.ready = false;
            s.damage = {};
            lock.unlock();
            sink(frame, ticket);
            lock.lock();
        }
    }

    std::shared_ptr<State> state_;
    std::thread worker_;
};
