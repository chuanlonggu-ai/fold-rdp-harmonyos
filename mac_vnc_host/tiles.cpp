// Lossless RFC 6143 tile repacking for the optional Mac VNC host.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {
bool appendRun(const uint8_t *&p, const uint8_t *end, size_t remaining,
               size_t &run) {
  run = 1;
  for (;;) {
    if (p == end)
      return false;
    unsigned n = *p++;
    if (run + n > remaining)
      return false;
    run += n;
    if (n != 255)
      return true;
  }
}

// Measure an already encoded tile without changing its palette or pixels.
bool skipTile(unsigned kind, int width, int height, size_t step,
              const uint8_t *&p, const uint8_t *end) {
  size_t remaining = static_cast<size_t>(width) * height;
  auto skip = [&](size_t count) {
    if (count > static_cast<size_t>(end - p))
      return false;
    p += count;
    return true;
  };
  if (kind == 0)
    return skip(remaining * step);
  if (kind == 1)
    return skip(step);
  if (kind >= 2 && kind <= 16) {
    const int bits = kind == 2 ? 1 : kind <= 4 ? 2 : 4;
    return skip(kind * step +
                static_cast<size_t>((width * bits + 7) / 8) * height);
  }
  if (kind != 128 && kind < 130)
    return false;
  const unsigned palette = kind & 127;
  if (!skip(palette * step))
    return false;
  while (remaining) {
    size_t run = 1;
    if (kind == 128) {
      if (!skip(step) || !appendRun(p, end, remaining, run))
        return false;
    } else {
      if (p == end)
        return false;
      const unsigned index = *p++;
      if ((index & 127) >= palette)
        return false;
      if (index >= 128 && !appendRun(p, end, remaining, run))
        return false;
    }
    remaining -= run;
  }
  return true;
}

void repackRaw(const uint8_t *data, size_t count, size_t step,
               std::vector<uint8_t> &result) {
  if (std::memcmp(data, data + step, (count - 1) * step) == 0) {
    result.push_back(1);
    result.insert(result.end(), data, data + step);
    return;
  }
  const size_t mark = result.size();
  result.push_back(128);
  for (size_t i = 0; i < count;) {
    const uint8_t *pixel = data + i * step;
    size_t next = i + 1;
    while (next < count && std::memcmp(pixel, data + next * step, step) == 0)
      ++next;
    result.insert(result.end(), pixel, pixel + step);
    size_t extra = next - i - 1;
    while (extra >= 255) {
      result.push_back(255);
      extra -= 255;
    }
    result.push_back(static_cast<uint8_t>(extra));
    if (result.size() - mark >= 1 + count * step) {
      result.resize(mark);
      result.push_back(0);
      result.insert(result.end(), data, data + count * step);
      return;
    }
    i = next;
  }
}
} // namespace

// The destination never needs more space than the inflated source.
extern "C" size_t fold_repack_tiles(const uint8_t *data, size_t size,
                                    unsigned w, unsigned h, unsigned step,
                                    uint8_t *out) {
  if (!data || !out || !size || !w || !h || w > 65535 || h > 65535 ||
      step < 1 || step > 4)
    return 0;
  try {
    const auto end = data + size;
    auto p = data;
    std::vector<uint8_t> result;
    result.reserve(std::min(size, static_cast<size_t>(65536)));
    for (unsigned y = 0; y < h; y += 64)
      for (unsigned x = 0; x < w; x += 64) {
        if (p == end)
          return 0;
        auto tile = p;
        unsigned kind = *p++;
        int tw = std::min(64U, w - x), th = std::min(64U, h - y);
        if (!skipTile(kind, tw, th, step, p, end))
          return 0;
        if (kind == 0)
          repackRaw(tile + 1, tw * th, step, result);
        else
          result.insert(result.end(), tile, p);
      }
    if (p != end || result.size() > size)
      return 0;
    std::memcpy(out, result.data(), result.size());
    return result.size();
  } catch (...) {
    return 0;
  }
}

// Convert negotiated Raw scanlines to the same compact pixel representation
// used by ZRLE. Packed and big-endian formats keep their wire byte order.
extern "C" size_t fold_pack_raw(const uint8_t *data, size_t size, unsigned w,
                                unsigned h, unsigned pixelBytes,
                                unsigned compactBytes, unsigned skip,
                                uint8_t *out, size_t capacity) {
  if (!data || !out || !w || !h || w > 16384 || h > 16384 || pixelBytes < 1 ||
      pixelBytes > 4 || compactBytes < 1 || compactBytes > pixelBytes ||
      skip > pixelBytes - compactBytes ||
      static_cast<size_t>(w) * h * pixelBytes != size)
    return 0;
  try {
    uint8_t compact[64 * 64 * 4];
    std::vector<uint8_t> tile;
    tile.reserve(sizeof(compact) + 1);
    size_t used = 0;
    for (unsigned y = 0; y < h; y += 64) {
      const unsigned height = std::min(64u, h - y);
      for (unsigned x = 0; x < w; x += 64) {
        const unsigned width = std::min(64u, w - x);
        auto dst = compact;
        for (unsigned row = 0; row < height; ++row) {
          auto src = data +
                     ((static_cast<size_t>(y + row) * w + x) * pixelBytes) +
                     skip;
          if (pixelBytes == compactBytes) {
            std::memcpy(dst, src, width * compactBytes);
            dst += width * compactBytes;
            continue;
          }
          for (unsigned col = 0; col < width; ++col) {
            std::memcpy(dst, src, compactBytes);
            src += pixelBytes;
            dst += compactBytes;
          }
        }
        tile.clear();
        repackRaw(compact, width * height, compactBytes, tile);
        if (tile.size() > capacity - used)
          return 0;
        std::memcpy(out + used, tile.data(), tile.size());
        used += tile.size();
      }
    }
    return used;
  } catch (...) {
    return 0;
  }
}
