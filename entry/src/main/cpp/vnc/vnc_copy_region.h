#pragma once

#include "vnc_monitor_region.h"

#include <algorithm>
#include <cstdint>
#include <vector>

// Pixel validity for the selected screen. A copy may refer to another monitor,
// pixels left over after unlock, or an area not covered by a split initial update.
class VncCopyRegion {
public:
    void select(const VncMonitorRegion& region, uint64_t revision) {
        if (revision_ == revision && region_ == region) return;
        region_ = region;
        revision_ = revision;
        invalidate();
    }
    void invalidate() {
        words_.clear();
        missing_ = static_cast<size_t>(region_.w) * region_.h;
    }
    bool matchesRevision(uint64_t revision) const { return revision_ == revision; }
    bool complete() const { return region_.valid() && missing_ == 0; }
    const VncMonitorRegion& region() const { return region_; }
    bool overlaps(int x, int y, int w, int h) const {
        return region_.valid() && x < region_.x + region_.w && region_.x < x + w &&
            y < region_.y + region_.h && region_.y < y + h;
    }
    bool containsPixels(int x, int y, int w, int h) const {
        if (!region_.valid() || x < region_.x || y < region_.y ||
            x + w > region_.x + region_.w || y + h > region_.y + region_.h) return false;
        if (complete()) return true;
        if (words_.empty()) return false;
        return visit(x, y, w, h, [&](size_t index, uint64_t mask) {
            return (words_[index] & mask) == mask;
        });
    }
    void mark(int x, int y, int w, int h) {
        if (complete() || !overlaps(x, y, w, h)) return;
        const int left = std::max(x, region_.x), top = std::max(y, region_.y);
        const int width = std::min(x + w, region_.x + region_.w) - left;
        const int height = std::min(y + h, region_.y + region_.h) - top;
        if (width == region_.w && height == region_.h) {
            missing_ = 0;
            return;
        }
        if (words_.empty()) words_.resize(rowWords() * region_.h);
        visit(left, top, width, height, [&](size_t index, uint64_t mask) {
            missing_ -= __builtin_popcountll(mask & ~words_[index]);
            words_[index] |= mask;
            return true;
        });
    }
private:
    size_t rowWords() const { return (region_.w + 63) / 64; }
    template<typename Fn>
    bool visit(int x, int y, int w, int h, Fn fn) const {
        const unsigned left = x - region_.x, right = left + w;
        for (int row = y - region_.y; row < y - region_.y + h; ++row) {
            const size_t base = static_cast<size_t>(row) * rowWords();
            for (unsigned word = left / 64; word <= (right - 1) / 64; ++word) {
                const unsigned start = std::max(left, word * 64) - word * 64;
                const unsigned end = std::min(right - word * 64, 64U);
                const uint64_t mask = (~uint64_t{0} << start) & (~uint64_t{0} >> (64 - end));
                if (!fn(base + word, mask)) return false;
            }
        }
        return true;
    }
    VncMonitorRegion region_;
    uint64_t revision_ = 0;
    size_t missing_ = 0;
    std::vector<uint64_t> words_;
};
