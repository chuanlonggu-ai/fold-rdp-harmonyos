#pragma once

#include "extensions/protocol_adapter.h"
#include "vnc_monitor_region.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

// Publish only requested monitor views. Pixels are copied while the complete RFB
// frame is valid; the UI never retains a pointer into the decoder framebuffer.
class VncMonitorFrames {
public:
    struct View {
        int desktopWidth, desktopHeight, x, y, width, height;
        int outputWidth, outputHeight;
        uint32_t sequence = 0;
        std::vector<uint8_t> pixels;
    };
    int subscribe(int dw, int dh, int x, int y, int w, int h) {
        if (!VncDesktop::accepts(dw, dh) || x < 0 || y < 0 || w <= 0 || h <= 0 ||
            w > dw - x || h > dh - y) return 0;
        std::lock_guard<std::mutex> lock(mutex_);
        if (views_.size() >= 8 || next_ == INT32_MAX) return 0;
        const double scale = std::min({1.0, 1600.0 / w, 1000.0 / h});
        try {
            views_.emplace(++next_, View{dw, dh, x, y, w, h,
                std::max(1, static_cast<int>(w * scale)), std::max(1, static_cast<int>(h * scale))});
        } catch (const std::bad_alloc&) { return 0; }
        return next_;
    }
    void remove(int token) {
        std::lock_guard<std::mutex> lock(mutex_);
        views_.erase(token);
    }
    void setMain(const VncMonitorRegion& r, bool visible) {
        std::lock_guard<std::mutex> lock(mutex_);
        main_ = r;
        mainVisible_ = visible;
    }
    VncMonitorSelection selection() {
        std::lock_guard<std::mutex> lock(mutex_);
        VncMonitorSelection result{main_.dw, main_.dh, {}};
        if (mainVisible_ && main_.valid()) result.screens.push_back(main_);
        for (const auto& entry : views_) {
            const auto& v = entry.second;
            VncMonitorRegion r{v.desktopWidth, v.desktopHeight, v.x, v.y, v.width, v.height};
            if (r.matches(result.dw, result.dh) &&
                std::find(result.screens.begin(), result.screens.end(), r) == result.screens.end())
                result.screens.push_back(r);
        }
        return result;
    }
    VncMonitorRegion mainForFrame(int w, int h) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!main_.matches(w, h)) return {w, h, 0, 0, w, h};
        return mainVisible_ ? main_ : VncMonitorRegion{w, h};
    }
    void publish(const VideoFrame& f) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& entry : views_) {
            View& v = entry.second;
            if (f.width != v.desktopWidth || f.height != v.desktopHeight) {
                v.pixels.clear(); continue;
            }
            const bool intersects = f.dirtyX < 0 || f.dirtyWidth <= 0 ||
                (f.dirtyX < v.x + v.width && f.dirtyY < v.y + v.height &&
                 f.dirtyX + f.dirtyWidth > v.x && f.dirtyY + f.dirtyHeight > v.y);
            const bool full = v.pixels.empty() || f.dirtyX < 0 || f.dirtyWidth <= 0;
            if (!full && !intersects) continue;
            if (!f.data || f.stride < f.width * 4 || f.size < static_cast<size_t>(f.stride) * f.height) continue;
            try { v.pixels.resize(static_cast<size_t>(v.outputWidth) * v.outputHeight * 4); }
            catch (const std::bad_alloc&) { continue; }
            // Project changed source pixels onto the nearest-neighbour sample grid.
            auto edge = [](int offset, int extent, int out) {
                if (offset <= 0) return 0;
                if (offset >= extent) return out;
                return (offset * (out - 1) + extent - 2) / std::max(1, extent - 1);
            };
            int left = full ? 0 : edge(f.dirtyX-v.x, v.width, v.outputWidth);
            int right = full ? v.outputWidth : edge(f.dirtyX+f.dirtyWidth-v.x, v.width, v.outputWidth);
            int top = full ? 0 : edge(f.dirtyY-v.y, v.height, v.outputHeight);
            int bottom = full ? v.outputHeight : edge(f.dirtyY+f.dirtyHeight-v.y, v.height, v.outputHeight);
            if (left >= right || top >= bottom) continue;
            for (int row = top; row < bottom; ++row) {
                const int sy = v.y + row * (v.height - 1) / std::max(1, v.outputHeight - 1);
                const uint8_t* source = f.data + static_cast<size_t>(sy) * f.stride + v.x * 4;
                uint8_t* dst = v.pixels.data() + static_cast<size_t>(row) * v.outputWidth * 4;
                if (v.width == v.outputWidth) { std::memcpy(dst + left * 4, source + left * 4, (right-left) * 4); continue; }
                for (int col = left; col < right; ++col) {
                    const int sx = col * (v.width - 1) / std::max(1, v.outputWidth - 1);
                    std::memcpy(dst + col * 4, source + sx * 4, 4);
                }
            }
            if (++v.sequence == 0) ++v.sequence;
        }
    }
    template<class Copy>
    bool read(int token, uint32_t previous, Copy copy) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = views_.find(token);
        if (it == views_.end()) return false;
        auto& v = it->second;
        if (!v.pixels.empty() && previous != v.sequence) copy(v);
        return true;
    }
private:
    std::mutex mutex_;
    std::map<int, View> views_;
    VncMonitorRegion main_;
    bool mainVisible_ = true;
    int next_ = 0;
};
