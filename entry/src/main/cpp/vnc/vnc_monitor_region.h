#pragma once

#include "vnc_desktop_geometry.h"
#include <algorithm>
#include <vector>

struct VncMonitorRegion {
    int dw = 0, dh = 0, x = 0, y = 0, w = 0, h = 0;
    bool matches(int width, int height) const { return dw == width && dh == height; }
    bool valid() const {
        return VncDesktop::accepts(dw, dh) && x >= 0 && y >= 0 && w > 0 && h > 0 &&
            x <= dw - w && y <= dh - h;
    }
    bool operator==(const VncMonitorRegion& r) const {
        return matches(r.dw, r.dh) && x == r.x && y == r.y && w == r.w && h == r.h;
    }
};

struct VncMonitorSelection {
    int dw, dh;
    std::vector<VncMonitorRegion> screens;
};
