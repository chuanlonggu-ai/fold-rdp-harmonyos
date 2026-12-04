#pragma once

#include "vnc_monitor_frames.h"
#include "vnc_texture_frame.h"

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

// Each slot owns a tightly packed copy of the selected screen. The consumer
// may block inside EGL. The producer continues updating the other slot from
// the decoder's authoritative framebuffer, never retaining its borrowed view.
class VncFramePresenter {
public:
    struct Ticket {
        VncScreenPresentation::Selection selection;
        uint64_t number = 0;
        uint64_t changedBytes = 0;
    };
    using Sink = std::function<void(const VideoFrame&, const Ticket&)>;
    explicit VncFramePresenter(Sink sink) : state_(std::make_shared<State>()) {
        worker_ = std::thread([state = state_, sink = std::move(sink)] { consume(*state, sink); });
    }
    ~VncFramePresenter() { stop(); }
    VncFramePresenter(const VncFramePresenter&) = delete;
    VncFramePresenter& operator=(const VncFramePresenter&) = delete;

    void stop() {
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->stopping = true;
        }
        state_->wake.notify_one();
        if (!worker_.joinable()) return;
        if (worker_.get_id() == std::this_thread::get_id()) worker_.detach();
        else worker_.join();
    }

    bool submit(const VideoFrame& frame, const Ticket& ticket) {
        if (!vncFrameHasPixels(frame)) return false;
        RawFrameDamage changed;
        const bool full = frame.dirtyX < 0;
        if (full) changed.add({0, 0, frame.width, frame.height});
        else if (frame.rawDamage) changed = *frame.rawDamage;
        else changed.add({frame.dirtyX, frame.dirtyY, frame.dirtyWidth, frame.dirtyHeight});
        if (!changed.size()) return false;
        for (auto r : changed) if (!r.inside(frame.width, frame.height)) return false;

        auto& s = *state_;
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.stopping || ticket.number <= s.ticket.number ||
            frame.vncConnectionSerial < s.frame.vncConnectionSerial ||
            ticket.selection.revision < s.ticket.selection.revision) return false;
        const bool reset = s.frame.width != frame.width || s.frame.height != frame.height ||
            s.ticket.selection.revision != ticket.selection.revision ||
            s.frame.vncConnectionSerial != frame.vncConnectionSerial;
        if (reset) {
            for (auto& slot : s.slots) slot.owed = {};
            s.pending = {};
            s.full = false;
        }
        // The newest snapshot is either the pending slot or the one currently
        // being displayed. Its pixels are read-only until the consumer returns.
        if (!full && !reset) {
            const auto& previous = s.slots[s.ready ? s.writer : 1-s.writer].pixels;
            changed = changedPixels(frame, previous, changed);
        }
        auto& writer = s.slots[s.writer];
        const RawDamageRect desktop{0, 0, frame.width, frame.height};
        RawFrameDamage copy = writer.owed;
        if (reset || full || writer.pixels.empty()) copy.add(desktop);
        else for (auto r : changed) copy.add(r);
        try {
            writer.pixels.resize(static_cast<size_t>(frame.width) * frame.height * 4);
        } catch (const std::bad_alloc&) {
            // A partially accumulated update cannot be presented. Recover
            // from the next complete authoritative view on either slot.
            s.frame = {};
            s.pending = {};
            s.ready = false;
            return false;
        }
        for (auto r : copy) {
            for (int y = r.y; y < r.y+r.h; ++y) {
                std::memcpy(writer.pixels.data() + (static_cast<size_t>(y)*frame.width+r.x)*4,
                            frame.data + static_cast<size_t>(y)*frame.stride + r.x*4,
                            static_cast<size_t>(r.w)*4);
            }
        }
        writer.owed = {};
        auto& other = s.slots[1-s.writer];
        if (reset || full) other.owed.add(desktop);
        else for (auto r : changed) other.owed.add(r);
        if (reset || full) s.full = true;
        if (!s.full) for (auto r : changed) s.pending.add(r);
        s.frame = frame;
        s.frame.data = nullptr;
        s.frame.rawDamage = nullptr;
        s.ticket = ticket;
        s.ready = true;
        s.wake.notify_one();
        return true;
    }

private:
    // Some servers re-encode a whole scrolling window, including unchanged
    // margins. Trim broad updates against the last complete selected screen.
    // Smaller updates keep their wire rectangles. Full-motion corners bypass
    // the scan because a conservative bounding box already covers the frame.
    static RawFrameDamage changedPixels(const VideoFrame& src, const std::vector<uint8_t>& previous,
                                        const RawFrameDamage& reported) {
        RawFrameDamage result;
        const int pitch = src.width * 4;
        auto differs = [&](int x, int y, int count) {
            return std::memcmp(src.data + size_t(y)*src.stride + x*4,
                               previous.data() + size_t(y)*pitch + x*4, size_t(count)*4) != 0;
        };
        for (auto r : reported) {
            const int right = r.x+r.w, bottom = r.y+r.h;
            if (r.area() < 128*1024 || reported.size() > 4 ||
                (differs(r.x,r.y,1) && differs(right-1,r.y,1) &&
                 differs(r.x,bottom-1,1) && differs(right-1,bottom-1,1))) {
                result.add(r);
                continue;
            }
            // Four vertical bands expose gaps between a sidebar, text and
            // other windows. At most 16 rectangles reach the existing merger.
            const int bandWidth = (r.w+3)/4;
            for (int x = r.x; x < right; x += bandWidth) {
                const int end = std::min(x+bandWidth, right);
                int top = r.y, last = bottom;
                while (top < last && !differs(x,top,end-x)) ++top;
                if (top == last) continue;
                while (last > top+1 && !differs(x,last-1,end-x)) --last;
                auto columnChanged = [&](int col, int count) {
                    for (int y = top; y < last; ++y)
                        if (differs(col,y,count)) return true;
                    return false;
                };
                constexpr int strip = 64;
                int left = x, limit = end;
                while (limit-left > strip && !columnChanged(left,strip)) left += strip;
                while (limit-left > strip && !columnChanged(limit-strip,strip)) limit -= strip;
                result.add({left,top,limit-left,last-top});
            }
        }
        return result;
    }
    struct Slot { std::vector<uint8_t> pixels; RawFrameDamage owed; };
    struct State {
        std::mutex mutex;
        std::condition_variable wake;
        Slot slots[2];
        unsigned writer = 0;
        RawFrameDamage pending;
        VideoFrame frame;
        Ticket ticket;
        bool full = false, ready = false, stopping = false;
    };
    static void consume(State& s, const Sink& sink) {
        std::unique_lock<std::mutex> lock(s.mutex);
        for (;;) {
            s.wake.wait(lock, [&]{ return s.ready || s.stopping; });
            if (s.stopping) return;
            auto frame = s.frame;
            const auto ticket = s.ticket;
            const auto damage = s.pending;
            const auto& pixels = s.slots[s.writer].pixels;
            frame.data = pixels.data();
            frame.size = pixels.size();
            frame.stride = frame.width*4;
            if (s.full) {
                frame.rawDamage = nullptr;
                frame.dirtyX = frame.dirtyY = -1;
                frame.dirtyWidth = frame.width;
                frame.dirtyHeight = frame.height;
            } else {
                auto b = damage.bounds();
                frame.rawDamage = &damage;
                frame.dirtyX = b.x; frame.dirtyY = b.y;
                frame.dirtyWidth = b.w; frame.dirtyHeight = b.h;
            }
            s.writer = 1-s.writer;
            s.ready = s.full = false;
            s.pending = {};
            lock.unlock();
            sink(frame, ticket);
            lock.lock();
        }
    }
    std::shared_ptr<State> state_;
    std::thread worker_;
};
