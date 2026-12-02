#pragma once

#include <cstdint>
#include <string>

namespace VncDesktop {
constexpr int kMaxEdge = 16384;
constexpr int kTextureEdge = 8192;
constexpr uint64_t kMaxPixels = 24ULL * 1024 * 1024; // 96 MiB of BGRA.

inline bool accepts(int width, int height) {
    return width > 0 && height > 0 && width <= kMaxEdge && height <= kMaxEdge &&
        static_cast<uint64_t>(width) * height <= kMaxPixels;
}

inline std::string sizeError(int width, int height) {
    return "VNC desktop size is outside the safe limit (" +
        std::to_string(width) + " x " + std::to_string(height) + ")";
}
}
