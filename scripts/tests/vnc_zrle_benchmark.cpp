// Offline CPU benchmark. Compile with the protocol and cursor sources and -lz.
// Input starts after zlib inflation. Times exclude network, GL and payload creation.
#include "vnc_rfb_protocol.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

namespace {
enum Profile { Raw, Solid, TwoColor, PlainRuns, PaletteRuns, Mixed };
const char* const names[] = {"raw", "solid", "two_color", "plain_runs", "palette_runs", "mixed"};
constexpr int width = 2560;

std::vector<uint8_t> makeTiles(int height, Profile profile) {
    std::vector<uint8_t> tiles;
    uint32_t seed = 331;
    auto next = [&] { seed = seed*1664525U + 1013904223U; return uint8_t(seed >> 24); };
    auto color = [&] {
        for (int component = 0; component < 3; ++component) tiles.push_back(next());
    };
    for (int y = 0; y < height; y += 64) {
        for (int x = 0; x < width; x += 64) {
            const int mode = profile == Mixed ? (x/64 + y/64) % 5 : int(profile);
            constexpr uint8_t tags[] = {0, 1, 2, 128, 130};
            tiles.push_back(tags[mode]);
            int remaining = std::min(height-y, 64) * 64;
            switch (mode) {
            case Raw:
                for (int i = 0; i < remaining; ++i) color();
                break;
            case Solid:
                color();
                break;
            case TwoColor:
                color(); color();
                for (int i = 0; i < remaining/8; ++i) tiles.push_back(next());
                break;
            default:
                if (mode == PaletteRuns) { color(); color(); }
                while (remaining) {
                    const int span = std::min(remaining, 1 + next()%43);
                    if (mode == PaletteRuns) tiles.push_back(0x80 | (next() & 1));
                    else color();
                    tiles.push_back(span-1);
                    remaining -= span;
                }
            }
        }
    }
    return tiles;
}
}

int main() {
    constexpr int stride = width*4+28;
    std::puts("height,profile,median_us,p95_us,padded_buffer_hash");
    for (int height : {32, 1440}) {
        for (Profile profile : {Raw, Solid, TwoColor, PlainRuns, PaletteRuns, Mixed}) {
            const auto tiles = makeTiles(height, profile);
            std::vector<uint8_t> out(stride*height, 0xd3);
            std::vector<double> samples;
            std::string error;
            const int iterations = height == 32 ? 160 : 40;
            for (int i = 0; i < iterations; ++i) {
                auto before = std::chrono::steady_clock::now();
                if (!VncRfbProtocol::decodeZrleTilesToBgra({}, width, height, tiles.data(),
                        tiles.size(), out.data(), out.size(), stride, error)) {
                    std::fprintf(stderr, "%s\n", error.c_str());
                    return 1;
                }
                auto duration = std::chrono::steady_clock::now() - before;
                if (i >= 5) samples.push_back(std::chrono::duration<double, std::micro>(duration).count());
            }
            std::sort(samples.begin(), samples.end());
            uint64_t hash = 1;
            for (auto value : out) hash = hash*1099511628211ULL ^ value;
            std::printf("%d,%s,%.1f,%.1f,%llx\n", height, names[profile], samples[samples.size()/2],
                        samples[samples.size()*95/100], static_cast<unsigned long long>(hash));
        }
    }
}
