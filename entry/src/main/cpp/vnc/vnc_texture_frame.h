#pragma once

#include "extensions/protocol_adapter.h"
#include "vnc_monitor_region.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <vector>

// The owner window uses the existing GPU renderer and its original input,
// scale and keyboard controls. Keep a packed native-resolution texture for
// the selected display only, and copy just intersecting dirty rows.
class VncMainMonitorFrame {
public:
    bool prepare(const VideoFrame& src, const VncMonitorRegion& r, VideoFrame& dst) {
        if (!r.valid() || !r.matches(src.width, src.height) || !src.data ||
            src.stride < src.width * 4 || src.size < static_cast<size_t>(src.stride) * src.height) return false;
        dst = src;
        if (r.w == r.dw && r.h == r.dh) {
            previous_ = {};
            if (!pixels_.empty()) std::vector<uint8_t>().swap(pixels_);
            return true;
        }
        const bool incremental = previous_ == r && src.dirtyX >= 0 && src.dirtyY >= 0 &&
            src.dirtyWidth > 0 && src.dirtyHeight > 0;
        const int x = incremental ? std::max(r.x, src.dirtyX) : r.x;
        const int y = incremental ? std::max(r.y, src.dirtyY) : r.y;
        const int endX = incremental ? std::min(r.x+r.w, src.dirtyX+src.dirtyWidth) : r.x+r.w;
        const int endY = incremental ? std::min(r.y+r.h, src.dirtyY+src.dirtyHeight) : r.y+r.h;
        if (x >= endX || y >= endY) return false;
        try { pixels_.resize(static_cast<size_t>(r.w) * r.h * 4); }
        catch (const std::bad_alloc&) { return false; }
        for (int row = y; row < endY; ++row) {
            std::memcpy(pixels_.data() + (static_cast<size_t>(row-r.y)*r.w + x-r.x)*4,
                src.data + static_cast<size_t>(row)*src.stride + x*4, (endX-x)*4);
        }
        previous_ = r;
        dst.width = r.w; dst.height = r.h; dst.stride = r.w*4;
        dst.data = pixels_.data(); dst.size = pixels_.size();
        dst.dirtyX = incremental ? x-r.x : -1; dst.dirtyY = incremental ? y-r.y : -1;
        dst.dirtyWidth = endX-x; dst.dirtyHeight = endY-y;
        return true;
    }
private:
    VncMonitorRegion previous_;
    std::vector<uint8_t> pixels_;
};

// Only the upload texture is reduced. RFB requests, pointer coordinates and
// the renderer's logical source size continue to use the full desktop.
class VncTextureFrame {
public:
    void invalidate() { sourceWidth_ = 0; }

    bool prepare(const VideoFrame& source, uint64_t generation, VideoFrame& upload, bool fast = false) {
        if (!VncDesktop::accepts(source.width, source.height) || !source.data ||
            source.stride < source.width * 4 ||
            source.size < static_cast<size_t>(source.stride) * source.height) return false;
        upload = source;
        const int edge = fast ? 1920 : VncDesktop::kTextureEdge;
        if (source.width <= edge && source.height <= edge) {
            invalidate();
            if (!pixels_.empty()) std::vector<uint8_t>().swap(pixels_);
            return true;
        }

        const int w = (source.width + 1) / 2;
        const int h = (source.height + 1) / 2;
        const bool dirty = sourceWidth_ == source.width && sourceHeight_ == source.height &&
            generation_ == generation && source.dirtyX >= 0 && source.dirtyY >= 0 &&
            source.dirtyWidth > 0 && source.dirtyHeight > 0 &&
            source.dirtyWidth <= source.width - source.dirtyX &&
            source.dirtyHeight <= source.height - source.dirtyY;
        const int left = dirty ? source.dirtyX / 2 : 0;
        const int top = dirty ? source.dirtyY / 2 : 0;
        const int right = dirty ? (source.dirtyX + source.dirtyWidth + 1) / 2 : w;
        const int bottom = dirty ? (source.dirtyY + source.dirtyHeight + 1) / 2 : h;

        try {
            pixels_.resize(static_cast<size_t>(w) * h * 4);
        } catch (const std::bad_alloc&) {
            invalidate();
            return false;
        }
        for (int y = top; y < bottom; ++y) {
            const int sy = y == h - 1 ? source.height - 1 : 2 * y;
            const uint8_t* row = source.data + static_cast<size_t>(sy) * source.stride;
            uint8_t* dst = pixels_.data() + (static_cast<size_t>(y) * w + left) * 4;
            for (int x = left; x < right; ++x, dst += 4) {
                const int sx = x == w - 1 ? source.width - 1 : 2 * x;
                std::memcpy(dst, row + sx * 4, 4);
            }
        }
        sourceWidth_ = source.width;
        sourceHeight_ = source.height;
        generation_ = generation;
        upload.data = pixels_.data();
        upload.size = pixels_.size();
        upload.width = w;
        upload.height = h;
        upload.stride = w * 4;
        upload.dirtyX = dirty ? left : -1;
        upload.dirtyY = dirty ? top : -1;
        upload.dirtyWidth = right - left;
        upload.dirtyHeight = bottom - top;
        return true;
    }

private:
    std::vector<uint8_t> pixels_;
    int sourceWidth_ = 0;
    int sourceHeight_ = 0;
    uint64_t generation_ = 0;
};
