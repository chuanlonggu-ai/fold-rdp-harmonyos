#pragma once

#include "extensions/protocol_adapter.h"
#include "vnc_monitor_region.h"
#include "render/raw_frame_damage.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <vector>

// The RFB receive thread owns the framebuffer until the synchronous presentation
// callback returns. GL accepts a padded row stride, including a view which ends
// part way through the final desktop row.
inline bool vncFrameHasPixels(const VideoFrame& frame) {
    if (!VncDesktop::accepts(frame.width, frame.height) || !frame.data ||
        frame.stride < frame.width * 4 || frame.stride % 4 != 0) return false;
    const size_t lastRowBytes = static_cast<size_t>(frame.width) * 4;
    return frame.size >= lastRowBytes && static_cast<size_t>(frame.height - 1) <=
        (frame.size - lastRowBytes) / static_cast<size_t>(frame.stride);
}

class VncMainMonitorFrame {
public:
    bool prepare(const VideoFrame& src, const VncMonitorRegion& region, VideoFrame& dst) {
        if (!region.valid() || !region.matches(src.width, src.height) || !vncFrameHasPixels(src))
            return false;
        const bool dirty = src.dirtyX >= 0 && src.dirtyY >= 0 &&
            src.dirtyWidth > 0 && src.dirtyHeight > 0;
        dst = src;
        dst.rawDamage = nullptr;
        if (dirty) {
            if (src.dirtyWidth > src.width - src.dirtyX || src.dirtyHeight > src.height - src.dirtyY)
                return false;
            const int x = std::max(region.x, src.dirtyX);
            const int y = std::max(region.y, src.dirtyY);
            const int right = std::min(region.x + region.w, src.dirtyX + src.dirtyWidth);
            const int bottom = std::min(region.y + region.h, src.dirtyY + src.dirtyHeight);
            if (x >= right || y >= bottom) return false;
            dst.dirtyX = x - region.x;
            dst.dirtyY = y - region.y;
            dst.dirtyWidth = right - x;
            dst.dirtyHeight = bottom - y;
        }
        if (dirty && src.rawDamage) {
            localDamage_ = src.rawDamage->clippedTo({region.x, region.y, region.w, region.h});
            if (localDamage_.size() == 0) return false;
            const auto box = localDamage_.bounds();
            dst.dirtyX = box.x; dst.dirtyY = box.y;
            dst.dirtyWidth = box.w; dst.dirtyHeight = box.h;
            dst.rawDamage = &localDamage_;
        }
        dst.width = region.w;
        dst.height = region.h;
        dst.data += static_cast<size_t>(region.y) * src.stride + region.x * 4;
        dst.size = static_cast<size_t>(region.h - 1) * src.stride + region.w * 4;
        if (!dirty || !(region == previous_)) {
            dst.rawDamage = nullptr;
            dst.dirtyX = dst.dirtyY = -1;
            dst.dirtyWidth = dst.width;
            dst.dirtyHeight = dst.height;
        }
        previous_ = region;
        return true;
    }
private:
    VncMonitorRegion previous_;
    RawFrameDamage localDamage_;
};

// Resample only the GPU upload. Pointer mapping and the renderer's logical
// source dimensions stay in the selected screen's original coordinate space.
class VncTextureFrame {
public:
    void invalidate() { sourceWidth_ = 0; }

    bool prepare(const VideoFrame& source, uint64_t generation, VideoFrame& upload,
                 int outputWidth = 0, int outputHeight = 0) {
        if (!vncFrameHasPixels(source)) return false;
        upload = source;
        const bool reduce = source.width > VncDesktop::kTextureEdge || source.height > VncDesktop::kTextureEdge;
        const bool automatic = outputWidth == 0 && outputHeight == 0;
        const int w = automatic ? (reduce ? (source.width+1)/2 : source.width) : outputWidth;
        const int h = automatic ? (reduce ? (source.height+1)/2 : source.height) : outputHeight;
        if (!VncDesktop::accepts(w, h) || w > VncDesktop::kTextureEdge || h > VncDesktop::kTextureEdge)
            return false;
        const bool sameGrid = sourceWidth_ == source.width && sourceHeight_ == source.height &&
            outputWidth_ == w && outputHeight_ == h && generation_ == generation;
        if (sameGrid && source.rawDamage && !source.rawDamage->size()) {
            upload.size = 0;
            return true;
        }
        if (w == source.width && h == source.height) {
            if (!sameGrid) {
                upload.rawDamage = nullptr;
                upload.dirtyX = upload.dirtyY = -1;
                upload.dirtyWidth = w;
                upload.dirtyHeight = h;
                sourceWidth_ = outputWidth_ = w;
                sourceHeight_ = outputHeight_ = h;
                generation_ = generation;
                std::vector<uint8_t>().swap(pixels_);
            }
            return true;
        }
        const bool dirty = sameGrid && source.dirtyX >= 0 && source.dirtyY >= 0 &&
            source.dirtyWidth > 0 && source.dirtyHeight > 0 &&
            source.dirtyWidth <= source.width-source.dirtyX && source.dirtyHeight <= source.height-source.dirtyY;
        // Inverse of floor(i * (src-1) / (dst-1)). Include the last source pixel.
        auto edgeAt = [](int offset, int src, int dst) {
            if (offset <= 0) return 0;
            if (offset >= src || dst == 1) return dst;
            return (offset * (dst-1) + src-2) / (src-1);
        };
        scaledDamage_ = {};
        auto mapRect = [&](RawDamageRect r) {
            const int x = edgeAt(r.x, source.width, w);
            const int y = edgeAt(r.y, source.height, h);
            scaledDamage_.add({x, y, edgeAt(r.x+r.w, source.width, w)-x,
                                edgeAt(r.y+r.h, source.height, h)-y});
        };
        if (!dirty) {
            scaledDamage_.add({0, 0, w, h});
        } else if (source.rawDamage) {
            for (auto r : *source.rawDamage) {
                if (!r.inside(source.width, source.height)) return false;
                mapRect(r);
            }
        } else {
            mapRect({source.dirtyX, source.dirtyY, source.dirtyWidth, source.dirtyHeight});
        }
        if (scaledDamage_.size() == 0) {
            upload.size = 0; // No selected sample changed.
            return true;
        }
        try {
            pixels_.resize(static_cast<size_t>(w) * h * 4);
            if (!sameGrid) {
                columns_.resize(w);
                for (int x = 0; x < w; ++x) columns_[x] = x * (source.width-1) / std::max(1, w-1);
            }
        } catch (const std::bad_alloc&) {
            invalidate();
            return false;
        }
        for (auto r : scaledDamage_) {
            for (int y = r.y; y < r.y+r.h; ++y) {
                const int sy = y * (source.height-1) / std::max(1, h-1);
                const uint8_t* row = source.data + static_cast<size_t>(sy) * source.stride;
                uint8_t* dst = pixels_.data() + (static_cast<size_t>(y) * w + r.x) * 4;
                for (int x = r.x; x < r.x+r.w; ++x, dst += 4) std::memcpy(dst, row + columns_[x]*4, 4);
            }
        }
        const auto bounds = scaledDamage_.bounds();
        outputWidth_ = w;
        outputHeight_ = h;
        sourceWidth_ = source.width;
        sourceHeight_ = source.height;
        generation_ = generation;
        upload.rawDamage = dirty ? &scaledDamage_ : nullptr;
        upload.data = pixels_.data();
        upload.size = pixels_.size();
        upload.width = w;
        upload.height = h;
        upload.stride = w * 4;
        upload.dirtyX = dirty ? bounds.x : -1;
        upload.dirtyY = dirty ? bounds.y : -1;
        upload.dirtyWidth = bounds.w;
        upload.dirtyHeight = bounds.h;
        return true;
    }

private:
    std::vector<uint8_t> pixels_;
    RawFrameDamage scaledDamage_;
    std::vector<int> columns_;
    int outputWidth_ = 0, outputHeight_ = 0;
    int sourceWidth_ = 0;
    int sourceHeight_ = 0;
    uint64_t generation_ = 0;
};
