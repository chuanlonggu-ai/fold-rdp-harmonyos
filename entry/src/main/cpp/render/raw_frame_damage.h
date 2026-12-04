#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

// Rectangles are in source-pixel coordinates. Bounds are validated by the RFB
// decoder; the renderer independently checks the final texture coordinates.
struct RawDamageRect {
    int x, y, w, h;
    int64_t area() const { return static_cast<int64_t>(w) * h; }
    bool inside(int width, int height) const {
        return x >= 0 && y >= 0 && w > 0 && h > 0 && w <= width && h <= height &&
            x <= width - w && y <= height - h;
    }
    RawDamageRect intersection(RawDamageRect r) const {
        const int left = std::max(x, r.x), top = std::max(y, r.y);
        return {left, top, std::min(x+w, r.x+r.w)-left, std::min(y+h, r.y+r.h)-top};
    }
    RawDamageRect united(RawDamageRect r) const {
        const int left = std::min(x, r.x), top = std::min(y, r.y);
        return {left, top, std::max(x+w, r.x+r.w)-left, std::max(y+h, r.y+r.h)-top};
    }
};

class RawFrameDamage {
public:
    // Keep driver calls bounded even when a server sends thousands of rectangles.
    void add(RawDamageRect r) {
        if (r.w <= 0 || r.h <= 0) return;
        if (collapsed_) {
            rects_[0] = rects_[0].united(r);
            return;
        }
        for (unsigned i = 0; i < count_;) {
            const auto joined = rects_[i].united(r);
            if (joined.area() <= rects_[i].area() + r.area()) {
                r = joined;
                rects_[i] = rects_[--count_];
                i = 0;
            } else {
                ++i;
            }
        }
        if (count_ == rects_.size()) {
            for (auto existing : *this) r = r.united(existing);
            collapsed_ = true;
            count_ = 0;
        }
        rects_[count_++] = r;
    }
    RawFrameDamage clippedTo(RawDamageRect screen) const {
        RawFrameDamage result;
        for (auto r : *this) {
            auto hit = r.intersection(screen);
            hit.x -= screen.x;
            hit.y -= screen.y;
            result.add(hit);
        }
        return result;
    }
    const RawDamageRect* begin() const { return rects_.data(); }
    const RawDamageRect* end() const { return begin()+count_; }
    unsigned size() const { return count_; }
    RawDamageRect bounds() const {
        RawDamageRect r{};
        for (auto item : *this) r = r.w ? r.united(item) : item;
        return r;
    }

private:
    std::array<RawDamageRect, 16> rects_{};
    unsigned count_ = 0;
    bool collapsed_ = false;
};
