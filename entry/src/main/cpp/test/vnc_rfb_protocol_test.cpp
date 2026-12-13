/** Native tests for the shared RFB and UltraVNC wire contracts. */
#include "test_runner.h"
#include "vnc/vnc_rfb_protocol.h"
#include "vnc/vnc_transport_policy.h"
#include "vnc/vnc_texture_frame.h"
#include "vnc/vnc_copy_region.h"
#include "vnc/vnc_monitor_frames.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <zlib.h>

namespace {

VncRfbProtocol::PixelFormat rgba8888Format() {
    VncRfbProtocol::PixelFormat format;
    format.bitsPerPixel = 32;
    format.depth = 24;
    format.bigEndian = false;
    format.trueColor = true;
    format.redMax = 255;
    format.greenMax = 255;
    format.blueMax = 255;
    format.redShift = 16;
    format.greenShift = 8;
    format.blueShift = 0;
    return format;
}

VncRfbProtocol::PixelFormat rgb565Format() {
    VncRfbProtocol::PixelFormat format;
    format.bitsPerPixel = 16;
    format.depth = 16;
    format.bigEndian = false;
    format.trueColor = true;
    format.redMax = 31;
    format.greenMax = 63;
    format.blueMax = 31;
    format.redShift = 11;
    format.greenShift = 5;
    format.blueShift = 0;
    return format;
}

VncRfbProtocol::PixelFormat rgb332Format() {
    VncRfbProtocol::PixelFormat format;
    format.bitsPerPixel = 8;
    format.depth = 8;
    format.bigEndian = false;
    format.trueColor = true;
    format.redMax = 7;
    format.greenMax = 7;
    format.blueMax = 3;
    format.redShift = 5;
    format.greenShift = 2;
    format.blueShift = 0;
    return format;
}

std::vector<uint8_t> deflateSyncFlush(z_stream& stream,
                                      const std::vector<uint8_t>& input) {
    std::vector<uint8_t> output;
    stream.next_in = const_cast<Bytef*>(
        reinterpret_cast<const Bytef*>(input.data()));
    stream.avail_in = static_cast<uInt>(input.size());
    std::array<uint8_t, 256> buffer = {0};
    do {
        stream.next_out = reinterpret_cast<Bytef*>(buffer.data());
        stream.avail_out = static_cast<uInt>(buffer.size());
        const int result = deflate(&stream, Z_SYNC_FLUSH);
        if (result != Z_OK) {
            return {};
        }
        output.insert(output.end(), buffer.begin(),
                      buffer.begin() + static_cast<std::ptrdiff_t>(
                          buffer.size() - stream.avail_out));
    } while (stream.avail_in != 0 || stream.avail_out == 0);
    return output;
}

} // namespace

RDP_TEST_CASE(vnc_rfb_client_init_is_shared_one_byte) {
    RDP_ASSERT_EQ(VncRfbProtocol::clientInitSharedFlag(), static_cast<uint8_t>(1));
}

RDP_TEST_CASE(vnc_rfb_minor_normalization_is_fail_closed) {
    RDP_ASSERT_EQ(VncRfbProtocol::normalizeRfbMinor(3), 3);
    RDP_ASSERT_EQ(VncRfbProtocol::normalizeRfbMinor(7), 7);
    RDP_ASSERT_EQ(VncRfbProtocol::normalizeRfbMinor(8), 8);
    RDP_ASSERT_EQ(VncRfbProtocol::normalizeRfbMinor(4), 3);
    RDP_ASSERT_EQ(VncRfbProtocol::normalizeRfbMinor(6), 3);
    RDP_ASSERT_EQ(VncRfbProtocol::normalizeRfbMinor(9), 3);
    RDP_ASSERT_EQ(VncRfbProtocol::normalizeRfbMinor(889), 3);
    RDP_ASSERT(VncRfbProtocol::keepsLocalCursorDuringBootstrap(3));
    RDP_ASSERT(!VncRfbProtocol::keepsLocalCursorDuringBootstrap(7));
    RDP_ASSERT(!VncRfbProtocol::keepsLocalCursorDuringBootstrap(8));
}

RDP_TEST_CASE(vnc_rfb_security_result_contract_matches_version) {
    RDP_ASSERT(!VncRfbProtocol::securityResultExpected(3, 1));
    RDP_ASSERT(!VncRfbProtocol::securityResultExpected(7, 1));
    RDP_ASSERT(VncRfbProtocol::securityResultExpected(8, 1));
    RDP_ASSERT(VncRfbProtocol::securityResultExpected(3, 2));
    RDP_ASSERT(VncRfbProtocol::securityResultExpected(7, 2));
    RDP_ASSERT(VncRfbProtocol::securityResultExpected(8, 2));
}

RDP_TEST_CASE(vnc_framebuffer_update_request_has_exact_rfb_wire_layout) {
    const std::vector<uint8_t> initial =
        VncRfbProtocol::buildFramebufferUpdateRequest(false, 1920, 1080);
    RDP_ASSERT_EQ(initial.size(), static_cast<size_t>(10));
    const std::vector<uint8_t> expectedInitial = {
        3, 0, 0, 0, 0, 0, 7, 128, 4, 56,
    };
    RDP_ASSERT(initial == expectedInitial);

    const std::vector<uint8_t> incremental =
        VncRfbProtocol::buildFramebufferUpdateRequest(true, 2560, 1600);
    RDP_ASSERT_EQ(incremental.size(), static_cast<size_t>(10));
    const std::vector<uint8_t> expectedIncremental = {
        3, 1, 0, 0, 0, 0, 10, 0, 6, 64,
    };
    RDP_ASSERT(incremental == expectedIncremental);
}

RDP_TEST_CASE(vnc_pointer_wheel_burst_preserves_buttons_direction_and_coordinates) {
    const std::vector<uint8_t> positive =
        VncRfbProtocol::buildPointerWheelBurst(1, -4, 999, 3, 640, 480);
    RDP_ASSERT_EQ(positive.size(), static_cast<size_t>(36));
    const std::vector<uint8_t> expectedStep = {
        5, 9, 0, 0, 1, 223,
        5, 1, 0, 0, 1, 223,
    };
    for (size_t offset = 0; offset < positive.size(); offset += expectedStep.size()) {
        RDP_ASSERT(std::equal(expectedStep.begin(), expectedStep.end(), positive.begin() + offset));
    }

    const std::vector<uint8_t> negative =
        VncRfbProtocol::buildPointerWheelBurst(2, 300, 200, -2, 640, 480);
    RDP_ASSERT_EQ(negative.size(), static_cast<size_t>(24));
    RDP_ASSERT_EQ(negative[1], static_cast<uint8_t>(18));
    RDP_ASSERT_EQ(negative[7], static_cast<uint8_t>(2));
    RDP_ASSERT_EQ(negative[2], static_cast<uint8_t>(1));
    RDP_ASSERT_EQ(negative[3], static_cast<uint8_t>(44));
    RDP_ASSERT_EQ(negative[4], static_cast<uint8_t>(0));
    RDP_ASSERT_EQ(negative[5], static_cast<uint8_t>(200));

    const std::vector<uint8_t> capped =
        VncRfbProtocol::buildPointerWheelBurst(7, 1, 1, 1000, 2, 2);
    RDP_ASSERT_EQ(capped.size(),
        static_cast<size_t>(VncRfbProtocol::kMaxWheelBurstSteps * 12));
    RDP_ASSERT_EQ(capped[1], static_cast<uint8_t>(15));
    RDP_ASSERT_EQ(capped[7], static_cast<uint8_t>(7));
    const std::vector<uint8_t> tenTimesMouse =
        VncRfbProtocol::buildPointerWheelBurst(0, 10, 20, 80, 100, 100);
    RDP_ASSERT_EQ(tenTimesMouse.size(), static_cast<size_t>(80 * 12));
    for (size_t offset = 0; offset < tenTimesMouse.size(); offset += 12U) {
        RDP_ASSERT_EQ(tenTimesMouse[offset + 1], static_cast<uint8_t>(8));
        RDP_ASSERT_EQ(tenTimesMouse[offset + 7], static_cast<uint8_t>(0));
    }
    RDP_ASSERT(VncRfbProtocol::buildPointerWheelBurst(0, 0, 0, 0, 1, 1).empty());
}

RDP_TEST_CASE(vnc_pixel_format_policy_is_bounded_and_wire_exact) {
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("32", "speed", 9000000), 32);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("16", "quality", 100), 16);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("8", "balanced", 100), 8);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("auto", "speed", 100), 16);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("auto", "speed",
        9ULL * 1024ULL * 1024ULL), 16);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("auto", "balanced",
        5ULL * 1024ULL * 1024ULL), 16);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("auto", "balanced",
        4ULL * 1024ULL * 1024ULL), 32);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("auto", "balanced",
        5ULL * 1024ULL * 1024ULL, 3), 16);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("auto", "speed", 100, 3), 16);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("8", "speed", 100, 3), 16);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("16", "speed", 100, 3), 16);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("32", "speed", 100, 3), 32);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("auto", "quality", 100), 32);
    RDP_ASSERT_EQ(VncRfbProtocol::effectiveTrueColorDepth("auto", "quality",
        5ULL * 1024ULL * 1024ULL), 32);

    const std::vector<uint8_t> format16 = VncRfbProtocol::buildSetPixelFormat(16);
    RDP_ASSERT_EQ(format16.size(), static_cast<size_t>(20));
    RDP_ASSERT_EQ(format16[0], static_cast<uint8_t>(0));
    RDP_ASSERT_EQ(format16[4], static_cast<uint8_t>(16));
    RDP_ASSERT_EQ(format16[5], static_cast<uint8_t>(16));
    RDP_ASSERT_EQ(format16[9], static_cast<uint8_t>(31));
    RDP_ASSERT_EQ(format16[11], static_cast<uint8_t>(63));
    RDP_ASSERT_EQ(format16[14], static_cast<uint8_t>(11));

    const std::vector<uint8_t> format8 = VncRfbProtocol::buildSetPixelFormat(8);
    RDP_ASSERT_EQ(format8.size(), static_cast<size_t>(20));
    RDP_ASSERT_EQ(format8[4], static_cast<uint8_t>(8));
    RDP_ASSERT_EQ(format8[5], static_cast<uint8_t>(8));
    RDP_ASSERT_EQ(format8[9], static_cast<uint8_t>(7));
    RDP_ASSERT_EQ(format8[11], static_cast<uint8_t>(7));
    RDP_ASSERT_EQ(format8[13], static_cast<uint8_t>(3));
    RDP_ASSERT_EQ(format8[14], static_cast<uint8_t>(5));
    RDP_ASSERT_EQ(format8[15], static_cast<uint8_t>(2));
}

RDP_TEST_CASE(vnc_set_encodings_advertises_cursor_and_bounded_zrle_with_raw_fallback) {
    const std::vector<uint8_t> automatic =
        VncRfbProtocol::buildSetEncodings("auto");
    const std::vector<uint8_t> expectedAutomatic = {
        2, 0, 0, 8,
        0, 0, 0, 16,
        0, 0, 0, 1,
        0, 0, 0, 0,
        255, 255, 255, 17,
        255, 255, 255, 33, 255, 255, 254, 204,
        255, 255, 255, 32,
        255, 255, 128, 5,
    };
    RDP_ASSERT(automatic == expectedAutomatic);
    RDP_ASSERT(VncRfbProtocol::buildSetEncodings("zrle") == expectedAutomatic);

    const std::vector<uint8_t> raw =
        VncRfbProtocol::buildSetEncodings("raw");
    const std::vector<uint8_t> expectedRaw = {
        2, 0, 0, 7,
        0, 0, 0, 1,
        0, 0, 0, 0,
        255, 255, 255, 17,
        255, 255, 255, 33, 255, 255, 254, 204,
        255, 255, 255, 32,
        255, 255, 128, 5,
    };
    RDP_ASSERT(raw == expectedRaw);
}

RDP_TEST_CASE(ultravnc_monitor_selection_wire_contract_is_explicit) {
    const std::vector<uint8_t> request =
        VncRfbProtocol::buildUltraVncSetMonitor(2);
    RDP_ASSERT(request == std::vector<uint8_t>({254, 2, 0, 0}));

    uint8_t monitorCount = 0;
    const uint8_t info[] = {3, 0, 0};
    RDP_ASSERT(VncRfbProtocol::parseUltraVncMonitorInfo(
        info, sizeof(info), monitorCount));
    RDP_ASSERT_EQ(monitorCount, static_cast<uint8_t>(3));
    RDP_ASSERT(!VncRfbProtocol::parseUltraVncMonitorInfo(
        info, sizeof(info) - 1U, monitorCount));
    RDP_ASSERT(!VncRfbProtocol::parseUltraVncMonitorInfo(
        nullptr, sizeof(info), monitorCount));
}

RDP_TEST_CASE(vnc_text_input_uses_key_events_independent_of_clipboard_policy) {
    RDP_ASSERT(VncRfbProtocol::canSendTextInput(false, true, true));
    RDP_ASSERT(VncRfbProtocol::canSendTextInput(false, false, true));
    RDP_ASSERT(!VncRfbProtocol::canSendTextInput(true, true, true));
    RDP_ASSERT(!VncRfbProtocol::canSendTextInput(true, false, true));
    RDP_ASSERT(!VncRfbProtocol::canSendTextInput(false, true, false));

    std::vector<uint8_t> packet;
    std::string error;
    RDP_ASSERT(VncRfbProtocol::buildTextKeyEvents("A", packet, error));
    const std::vector<uint8_t> expected = {
        4, 1, 0, 0, 0, 0, 0, 0x41,
        4, 0, 0, 0, 0, 0, 0, 0x41,
    };
    RDP_ASSERT(packet == expected);
}

RDP_TEST_CASE(vnc_text_input_maps_latin1_and_unicode_keysyms) {
    std::vector<uint8_t> packet;
    std::string error;
    RDP_ASSERT(VncRfbProtocol::buildTextKeyEvents(
        std::string("A\xC3\xA9\xE4\xB8\xAD"), packet, error));
    RDP_ASSERT_EQ(packet.size(), static_cast<size_t>(48));
    RDP_ASSERT_EQ(packet[7], static_cast<uint8_t>(0x41));
    RDP_ASSERT_EQ(packet[23], static_cast<uint8_t>(0xE9));
    RDP_ASSERT_EQ(packet[36], static_cast<uint8_t>(0x01));
    RDP_ASSERT_EQ(packet[37], static_cast<uint8_t>(0x00));
    RDP_ASSERT_EQ(packet[38], static_cast<uint8_t>(0x4E));
    RDP_ASSERT_EQ(packet[39], static_cast<uint8_t>(0x2D));
    RDP_ASSERT_EQ(packet[44], static_cast<uint8_t>(0x01));
    RDP_ASSERT_EQ(packet[45], static_cast<uint8_t>(0x00));
    RDP_ASSERT_EQ(packet[46], static_cast<uint8_t>(0x4E));
    RDP_ASSERT_EQ(packet[47], static_cast<uint8_t>(0x2D));
}

RDP_TEST_CASE(vnc_text_input_rejects_malformed_utf8_without_partial_packets) {
    const std::vector<std::string> malformed = {
        std::string("\xC0\xAF", 2),
        std::string("\xE2\x82", 2),
        std::string("\xED\xA0\x80", 3),
        std::string("\xF4\x90\x80\x80", 4),
    };
    for (const std::string& text : malformed) {
        std::vector<uint8_t> packet = {1, 2, 3};
        std::string error;
        RDP_ASSERT(!VncRfbProtocol::buildTextKeyEvents(text, packet, error));
        RDP_ASSERT(packet.empty());
        RDP_ASSERT(!error.empty());
    }
}

RDP_TEST_CASE(vnc_rgb565_raw_tiles_preserve_all_channel_values) {
    constexpr int edge = 256;
    std::vector<uint8_t> wire;
    for (int top = 0; top < edge; top += 64) {
        for (int left = 0; left < edge; left += 64) {
            wire.push_back(0);
            for (int y = top; y < top + 64; ++y) {
                for (int x = left; x < left + 64; ++x) {
                    wire.push_back(static_cast<uint8_t>(x));
                    wire.push_back(static_cast<uint8_t>(y));
                }
            }
        }
    }
    std::vector<uint8_t> rgba, bgra(edge * edge * 4);
    std::string error;
    const auto format = rgb565Format();
    RDP_ASSERT(VncRfbProtocol::decodeZrleTiles(format, edge, edge, wire.data(), wire.size(), rgba, error));
    RDP_ASSERT(VncRfbProtocol::decodeZrleTilesToBgra(format, edge, edge, wire.data(), wire.size(),
        bgra.data(), bgra.size(), edge * 4, error));
    for (unsigned v = 0; v < edge * edge; ++v) {
        const auto* rgb = &rgba[v * 4];
        const auto* bgr = &bgra[v * 4];
        RDP_ASSERT(rgb[0] == (v >> 11) * 255 / 31 && rgb[0] == bgr[2]);
        RDP_ASSERT(rgb[1] == ((v >> 5) & 63) * 255 / 63 && rgb[1] == bgr[1]);
        RDP_ASSERT(rgb[2] == (v & 31) * 255 / 31 && rgb[2] == bgr[0]);
        RDP_ASSERT(rgb[3] == 255 && bgr[3] == 255);
    }
}

RDP_TEST_CASE(vnc_zrle_decodes_negotiated_8_16_and_big_endian_32_bit_pixels) {
    std::string error;
    std::vector<uint8_t> rgba;

    const VncRfbProtocol::PixelFormat format8 = rgb332Format();
    const std::vector<uint8_t> solid8 = {1, 0xE0};
    RDP_ASSERT_EQ(VncRfbProtocol::compactPixelBytes(format8), static_cast<size_t>(1));
    RDP_ASSERT(VncRfbProtocol::decodeZrleTiles(
        format8, 1, 1, solid8.data(), solid8.size(), rgba, error));
    RDP_ASSERT(rgba == std::vector<uint8_t>({255, 0, 0, 255}));

    const VncRfbProtocol::PixelFormat format16 = rgb565Format();
    const std::vector<uint8_t> solid16 = {1, 0xE0, 0x07};
    RDP_ASSERT_EQ(VncRfbProtocol::compactPixelBytes(format16), static_cast<size_t>(2));
    RDP_ASSERT(VncRfbProtocol::decodeZrleTiles(
        format16, 1, 1, solid16.data(), solid16.size(), rgba, error));
    RDP_ASSERT(rgba == std::vector<uint8_t>({0, 255, 0, 255}));

    VncRfbProtocol::PixelFormat bigEndian = rgba8888Format();
    bigEndian.bigEndian = true;
    const std::vector<uint8_t> solid32BigEndian = {1, 0x00, 0x00, 0xFF};
    RDP_ASSERT_EQ(VncRfbProtocol::compactPixelBytes(bigEndian), static_cast<size_t>(3));
    RDP_ASSERT(VncRfbProtocol::decodeZrleTiles(
        bigEndian, 1, 1, solid32BigEndian.data(), solid32BigEndian.size(), rgba, error));
    RDP_ASSERT(rgba == std::vector<uint8_t>({0, 0, 255, 255}));
}

RDP_TEST_CASE(vnc_zrle_decodes_raw_solid_packed_and_rle_tiles) {
    const VncRfbProtocol::PixelFormat format = rgba8888Format();
    RDP_ASSERT_EQ(VncRfbProtocol::compactPixelBytes(format), static_cast<size_t>(3));
    std::string error;
    std::vector<uint8_t> rgba;

    const std::vector<uint8_t> raw = {
        0,
        0, 0, 255,
        255, 0, 0,
    };
    RDP_ASSERT(VncRfbProtocol::decodeZrleTiles(
        format, 2, 1, raw.data(), raw.size(), rgba, error));
    RDP_ASSERT(rgba == std::vector<uint8_t>({
        255, 0, 0, 255,
        0, 0, 255, 255,
    }));

    const std::vector<uint8_t> solid = {1, 0, 255, 0};
    RDP_ASSERT(VncRfbProtocol::decodeZrleTiles(
        format, 3, 1, solid.data(), solid.size(), rgba, error));
    RDP_ASSERT(rgba == std::vector<uint8_t>({
        0, 255, 0, 255,
        0, 255, 0, 255,
        0, 255, 0, 255,
    }));

    const std::vector<uint8_t> packed = {
        2,
        0, 0, 255,
        255, 0, 0,
        0x40,
    };
    RDP_ASSERT(VncRfbProtocol::decodeZrleTiles(
        format, 2, 1, packed.data(), packed.size(), rgba, error));
    RDP_ASSERT(rgba == std::vector<uint8_t>({
        255, 0, 0, 255,
        0, 0, 255, 255,
    }));

    const std::vector<uint8_t> plainRle = {
        128,
        0, 0, 255,
        2,
    };
    RDP_ASSERT(VncRfbProtocol::decodeZrleTiles(
        format, 3, 1, plainRle.data(), plainRle.size(), rgba, error));
    RDP_ASSERT_EQ(rgba.size(), static_cast<size_t>(12));
    RDP_ASSERT_EQ(rgba[0], static_cast<uint8_t>(255));
    RDP_ASSERT_EQ(rgba[8], static_cast<uint8_t>(255));

    const std::vector<uint8_t> paletteRle = {
        130,
        0, 0, 255,
        255, 0, 0,
        0x80, 1,
        1,
    };
    RDP_ASSERT(VncRfbProtocol::decodeZrleTiles(
        format, 3, 1, paletteRle.data(), paletteRle.size(), rgba, error));
    RDP_ASSERT(rgba == std::vector<uint8_t>({
        255, 0, 0, 255,
        255, 0, 0, 255,
        0, 0, 255, 255,
    }));
}

RDP_TEST_CASE(vnc_zrle_direct_bgra_decode_respects_stride_and_padding) {
    const VncRfbProtocol::PixelFormat format = rgba8888Format();
    const std::vector<uint8_t> solidRed = {1, 0, 0, 255};
    constexpr size_t stride = 16;
    std::vector<uint8_t> bgra(stride * 2U, 0xA5);
    std::string error;
    RDP_ASSERT(VncRfbProtocol::decodeZrleTilesToBgra(
        format, 3, 2, solidRed.data(), solidRed.size(),
        bgra.data(), bgra.size(), stride, error));
    for (size_t row = 0; row < 2; ++row) {
        for (size_t column = 0; column < 3; ++column) {
            const size_t offset = row * stride + column * 4U;
            RDP_ASSERT_EQ(bgra[offset], static_cast<uint8_t>(0));
            RDP_ASSERT_EQ(bgra[offset + 1], static_cast<uint8_t>(0));
            RDP_ASSERT_EQ(bgra[offset + 2], static_cast<uint8_t>(255));
            RDP_ASSERT_EQ(bgra[offset + 3], static_cast<uint8_t>(255));
        }
        for (size_t offset = row * stride + 12U;
             offset < (row + 1U) * stride; ++offset) {
            RDP_ASSERT_EQ(bgra[offset], static_cast<uint8_t>(0xA5));
        }
    }
}

RDP_TEST_CASE(vnc_zrle_direct_bgra_covers_speed_and_balanced_pixel_formats) {
    const std::array<VncRfbProtocol::PixelFormat, 2> formats = {
        rgb332Format(), rgb565Format(),
    };
    const std::array<std::vector<uint8_t>, 2> solidRedTiles = {
        std::vector<uint8_t> {1, 0xE0},
        std::vector<uint8_t> {1, 0x00, 0xF8},
    };
    for (size_t index = 0; index < formats.size(); ++index) {
        std::array<uint8_t, 4> bgra = {0, 0, 0, 0};
        std::string error;
        RDP_ASSERT(VncRfbProtocol::decodeZrleTilesToBgra(
            formats[index], 1, 1,
            solidRedTiles[index].data(), solidRedTiles[index].size(),
            bgra.data(), bgra.size(), 4U, error));
        RDP_ASSERT_EQ(bgra[0], static_cast<uint8_t>(0));
        RDP_ASSERT_EQ(bgra[1], static_cast<uint8_t>(0));
        RDP_ASSERT_EQ(bgra[2], static_cast<uint8_t>(255));
        RDP_ASSERT_EQ(bgra[3], static_cast<uint8_t>(255));
    }
}

RDP_TEST_CASE(vnc_zrle_parallel_direct_decode_matches_rgba_reference) {
    const VncRfbProtocol::PixelFormat format = rgba8888Format();
    constexpr int width = 640;
    constexpr int height = 512;
    const int columns = (width + 63) / 64;
    const int rows = (height + 63) / 64;
    std::vector<uint8_t> tiles;
    for (int tileY = 0; tileY < rows; ++tileY) {
        for (int tileX = 0; tileX < columns; ++tileX) {
            const bool red = ((tileX + tileY) & 1) == 0;
            tiles.push_back(1);
            tiles.push_back(static_cast<uint8_t>(red ? 0 : 255));
            tiles.push_back(0);
            tiles.push_back(static_cast<uint8_t>(red ? 255 : 0));
        }
    }

    std::vector<uint8_t> rgba;
    std::string error;
    RDP_ASSERT(VncRfbProtocol::decodeZrleTiles(
        format, width, height, tiles.data(), tiles.size(), rgba, error));
    std::vector<uint8_t> bgra(static_cast<size_t>(width) * height * 4U, 0);
    RDP_ASSERT(VncRfbProtocol::decodeZrleTilesToBgra(
        format, width, height, tiles.data(), tiles.size(),
        bgra.data(), bgra.size(), static_cast<size_t>(width) * 4U, error));
    RDP_ASSERT_EQ(bgra.size(), rgba.size());
    for (size_t offset = 0; offset < rgba.size(); offset += 4U) {
        RDP_ASSERT_EQ(bgra[offset], rgba[offset + 2U]);
        RDP_ASSERT_EQ(bgra[offset + 1U], rgba[offset + 1U]);
        RDP_ASSERT_EQ(bgra[offset + 2U], rgba[offset]);
        RDP_ASSERT_EQ(bgra[offset + 3U], rgba[offset + 3U]);
    }
}

RDP_TEST_CASE(vnc_zrle_direct_decode_fails_without_crossing_destination_bounds) {
    const VncRfbProtocol::PixelFormat format = rgba8888Format();
    const std::vector<uint8_t> malformed = {128, 0, 0, 255, 5};
    std::vector<uint8_t> guarded(32, 0x5A);
    std::string error;
    RDP_ASSERT(!VncRfbProtocol::decodeZrleTilesToBgra(
        format, 3, 1, malformed.data(), malformed.size(),
        guarded.data() + 8U, 12U, 12U, error));
    for (size_t index = 0; index < 8U; ++index) {
        RDP_ASSERT_EQ(guarded[index], static_cast<uint8_t>(0x5A));
    }
    for (size_t index = 20U; index < guarded.size(); ++index) {
        RDP_ASSERT_EQ(guarded[index], static_cast<uint8_t>(0x5A));
    }
    RDP_ASSERT(!VncRfbProtocol::decodeZrleTilesToBgra(
        format, 3, 1, malformed.data(), malformed.size(),
        guarded.data() + 8U, 11U, 12U, error));
}

RDP_TEST_CASE(vnc_zrle_rejects_palette_reuse_truncation_run_overflow_and_trailing_data) {
    const VncRfbProtocol::PixelFormat format = rgba8888Format();
    std::string error;
    std::vector<uint8_t> rgba;
    const std::vector<uint8_t> paletteReuse = {127};
    RDP_ASSERT(!VncRfbProtocol::decodeZrleTiles(
        format, 1, 1, paletteReuse.data(), paletteReuse.size(), rgba, error));
    const std::vector<uint8_t> rlePaletteReuse = {129};
    RDP_ASSERT(!VncRfbProtocol::decodeZrleTiles(
        format, 1, 1, rlePaletteReuse.data(), rlePaletteReuse.size(), rgba, error));
    const std::vector<uint8_t> truncated = {0, 0, 0};
    RDP_ASSERT(!VncRfbProtocol::decodeZrleTiles(
        format, 1, 1, truncated.data(), truncated.size(), rgba, error));
    const std::vector<uint8_t> runOverflow = {128, 0, 0, 255, 1};
    RDP_ASSERT(!VncRfbProtocol::decodeZrleTiles(
        format, 1, 1, runOverflow.data(), runOverflow.size(), rgba, error));
    const std::vector<uint8_t> trailing = {1, 0, 0, 255, 0};
    RDP_ASSERT(!VncRfbProtocol::decodeZrleTiles(
        format, 1, 1, trailing.data(), trailing.size(), rgba, error));
}

RDP_TEST_CASE(vnc_zrle_malformed_corpus_fails_closed_without_partial_output) {
    const VncRfbProtocol::PixelFormat format = rgba8888Format();
    const std::vector<std::vector<uint8_t>> malformed = {
        {},
        {17},
        {126},
        {127},
        {129},
        {1},
        {2, 0, 0, 255},
        {2, 0, 0, 255, 255, 0, 0},
        {128, 0, 0, 255},
        {128, 0, 0, 255, 255},
        {130, 0, 0, 255, 255, 0, 0, 2},
        {130, 0, 0, 255, 255, 0, 0, 0x80, 255},
        {255},
    };
    for (const std::vector<uint8_t>& bytes : malformed) {
        std::vector<uint8_t> rgba = {1, 2, 3, 4};
        std::string error;
        const uint8_t* data = bytes.empty() ? nullptr : bytes.data();
        RDP_ASSERT(!VncRfbProtocol::decodeZrleTiles(
            format, 3, 1, data, bytes.size(), rgba, error));
        RDP_ASSERT(rgba.empty());
        RDP_ASSERT(!error.empty());
    }
}

RDP_TEST_CASE(vnc_zrle_connection_stream_is_persistent_bounded_and_flush_checked) {
    z_stream compressor {};
    RDP_ASSERT_EQ(deflateInit(&compressor, Z_DEFAULT_COMPRESSION), Z_OK);
    const std::vector<uint8_t> firstPlain = {1, 0, 0, 255};
    const std::vector<uint8_t> secondPlain = {1, 0, 255, 0};
    const std::vector<uint8_t> firstCompressed =
        deflateSyncFlush(compressor, firstPlain);
    const std::vector<uint8_t> secondCompressed =
        deflateSyncFlush(compressor, secondPlain);
    deflateEnd(&compressor);
    RDP_ASSERT(!firstCompressed.empty());
    RDP_ASSERT(!secondCompressed.empty());

    VncRfbProtocol::ZrleInflater inflater;
    std::vector<uint8_t> output;
    std::string error;
    RDP_ASSERT(inflater.inflateChunk(
        firstCompressed.data(), firstCompressed.size(), 64, output, error));
    RDP_ASSERT(output == firstPlain);
    RDP_ASSERT(inflater.inflateChunk(
        secondCompressed.data(), secondCompressed.size(), 64, output, error));
    RDP_ASSERT(output == secondPlain);

    VncRfbProtocol::ZrleInflater truncatedInflater;
    RDP_ASSERT(!truncatedInflater.inflateChunk(
        firstCompressed.data(), firstCompressed.size() - 1, 64, output, error));

    z_stream bombCompressor {};
    RDP_ASSERT_EQ(deflateInit(&bombCompressor, Z_BEST_COMPRESSION), Z_OK);
    const std::vector<uint8_t> largePlain(4096, 0);
    const std::vector<uint8_t> bomb =
        deflateSyncFlush(bombCompressor, largePlain);
    deflateEnd(&bombCompressor);
    VncRfbProtocol::ZrleInflater boundedInflater;
    RDP_ASSERT(!boundedInflater.inflateChunk(
        bomb.data(), bomb.size(), 128, output, error));
}

RDP_TEST_CASE(vnc_zrle_reserves_for_payload_and_accepts_an_exact_chunk_limit) {
    z_stream compressor {};
    RDP_ASSERT_EQ(deflateInit(&compressor, Z_DEFAULT_COMPRESSION), Z_OK);
    const std::vector<uint8_t> small(8, 4);
    const std::vector<uint8_t> exact(64 * 1024, 11);
    const auto first = deflateSyncFlush(compressor, small);
    const auto second = deflateSyncFlush(compressor, exact);
    deflateEnd(&compressor);

    VncRfbProtocol::ZrleInflater inflater;
    std::vector<uint8_t> output;
    std::string error;
    RDP_ASSERT(inflater.inflateChunk(first.data(), first.size(), 64U << 20, output, error));
    RDP_ASSERT(output == small);
    RDP_ASSERT(output.capacity() < 64 * 1024);
    RDP_ASSERT(inflater.inflateChunk(second.data(), second.size(), exact.size(), output, error));
    RDP_ASSERT(output == exact);
}

RDP_TEST_CASE(vnc_zrle_decompressed_bound_is_finite_for_large_rectangles) {
    const VncRfbProtocol::PixelFormat format = rgba8888Format();
    size_t bound = 0;
    RDP_ASSERT(VncRfbProtocol::maxZrleDecodedBytes(2940, 1912, format, bound));
    RDP_ASSERT(bound > static_cast<size_t>(2940) * 1912 * 3);
    RDP_ASSERT(bound < static_cast<size_t>(64) * 1024 * 1024);
    RDP_ASSERT(!VncRfbProtocol::maxZrleDecodedBytes(0, 1912, format, bound));
}

RDP_TEST_CASE(vnc_frame_request_rate_policy_is_deterministic) {
    RDP_ASSERT_EQ(VncRfbProtocol::normalizeFrameRateLimit(0), 0);
    RDP_ASSERT_EQ(VncRfbProtocol::normalizeFrameRateLimit(15), 15);
    RDP_ASSERT_EQ(VncRfbProtocol::normalizeFrameRateLimit(60), 60);
    RDP_ASSERT_EQ(VncRfbProtocol::normalizeFrameRateLimit(37), 30);
    RDP_ASSERT_EQ(VncRfbProtocol::framebufferRequestIntervalMs(0), static_cast<uint64_t>(0));
    RDP_ASSERT_EQ(VncRfbProtocol::framebufferRequestIntervalMs(15), static_cast<uint64_t>(67));
    RDP_ASSERT_EQ(VncRfbProtocol::framebufferRequestIntervalMs(30), static_cast<uint64_t>(34));
    RDP_ASSERT_EQ(VncRfbProtocol::framebufferRequestIntervalMs(60), static_cast<uint64_t>(17));
}

RDP_TEST_CASE(vnc_ultravnc_mode12_field_is_exactly_250_bytes) {
    std::array<uint8_t, VncRfbProtocol::kUltraVncRepeaterFieldBytes> field = {0};
    std::string error;
    RDP_ASSERT(VncRfbProtocol::buildRepeaterTargetField("1234", field, error));
    RDP_ASSERT_EQ(field[0], static_cast<uint8_t>('I'));
    RDP_ASSERT_EQ(field[1], static_cast<uint8_t>('D'));
    RDP_ASSERT_EQ(field[2], static_cast<uint8_t>(':'));
    RDP_ASSERT_EQ(field[3], static_cast<uint8_t>('1'));
    RDP_ASSERT_EQ(field[6], static_cast<uint8_t>('4'));
    RDP_ASSERT_EQ(field[7], static_cast<uint8_t>(0));
    RDP_ASSERT_EQ(field.size(), VncRfbProtocol::kUltraVncRepeaterFieldBytes);

    std::string target;
    RDP_ASSERT(VncRfbProtocol::parseRepeaterTargetField(field.data(), field.size(), target, error));
    RDP_ASSERT(target == "1234");
}

RDP_TEST_CASE(vnc_ultravnc_mode2_fixture_uses_same_server_field_contract) {
    std::array<uint8_t, VncRfbProtocol::kUltraVncRepeaterFieldBytes> field = {0};
    std::string error;
    // Mode2 is the repeater's server-side listener. Its fixed field is still
    // covered here as a byte fixture, while the viewer transport rejects it.
    RDP_ASSERT(VncRfbProtocol::buildRepeaterTargetField("ID-42", field, error));
    RDP_ASSERT(vncNativeRepeaterViewerModeIsAvailable("mode12"));
    RDP_ASSERT(!vncNativeRepeaterViewerModeIsAvailable("mode2"));
}

RDP_TEST_CASE(vnc_ultravnc_banner_and_short_or_invalid_fields_fail_closed) {
    static constexpr char banner[] = "RFB 000.000\n";
    RDP_ASSERT(VncRfbProtocol::isUltraVncRepeaterBanner(
        reinterpret_cast<const uint8_t*>(banner), VncRfbProtocol::kProtocolVersionBytes));
    static constexpr char wrongBanner[] = "RFB 003.008\n";
    RDP_ASSERT(!VncRfbProtocol::isUltraVncRepeaterBanner(
        reinterpret_cast<const uint8_t*>(wrongBanner), VncRfbProtocol::kProtocolVersionBytes));

    std::array<uint8_t, VncRfbProtocol::kUltraVncRepeaterFieldBytes> field = {0};
    std::string error;
    std::string target;
    RDP_ASSERT(!VncRfbProtocol::parseRepeaterTargetField(field.data(), field.size() - 1,
                                                         target, error));
    field[0] = 'I';
    field[1] = 'D';
    field[2] = ':';
    field[3] = '1';
    field[8] = 'x';
    RDP_ASSERT(!VncRfbProtocol::parseRepeaterTargetField(field.data(), field.size(), target, error));
}

RDP_TEST_CASE(vnc_ultravnc_target_validation_rejects_empty_control_and_overflow) {
    std::array<uint8_t, VncRfbProtocol::kUltraVncRepeaterFieldBytes> field = {0};
    std::string error;
    RDP_ASSERT(!VncRfbProtocol::buildRepeaterTargetField("", field, error));
    RDP_ASSERT(!VncRfbProtocol::buildRepeaterTargetField("bad\nID", field, error));
    RDP_ASSERT(!VncRfbProtocol::buildRepeaterTargetField(
        std::string(VncRfbProtocol::kUltraVncRepeaterFieldBytes - 2, 'x'), field, error));
}

RDP_TEST_CASE(vnc_combined_desktop_is_bounded_before_allocation) {
    RDP_ASSERT(VncDesktop::accepts(8960, 2270));
    RDP_ASSERT(VncDesktop::accepts(16384, 1536));
    RDP_ASSERT(!VncDesktop::accepts(16384, 1537));
    RDP_ASSERT(!VncDesktop::accepts(16385, 1));
    RDP_ASSERT(!VncDesktop::accepts(0, 2160));
}

RDP_TEST_CASE(vnc_wide_texture_keeps_edges_and_rebuilds_on_surface_change) {
    VncTextureFrame texture;
    VideoFrame frame, upload;
    frame.width = 8960;
    frame.height = 5;
    frame.stride = frame.width * 4;
    std::vector<uint8_t> pixels(frame.stride * frame.height);
    frame.data = pixels.data();
    frame.size = pixels.size();
    pixels[0] = 11;
    pixels[pixels.size() - 4] = 22;
    RDP_ASSERT(texture.prepare(frame, 1, upload));
    RDP_ASSERT_EQ(upload.width, 4480);
    RDP_ASSERT_EQ(upload.height, 3);
    RDP_ASSERT_EQ(upload.data[0], 11);
    RDP_ASSERT_EQ(upload.data[upload.size - 4], 22);
    frame.dirtyX = frame.width - 1;
    frame.dirtyY = frame.height - 1;
    frame.dirtyWidth = frame.dirtyHeight = 1;
    pixels[pixels.size() - 4] = 33;
    RDP_ASSERT(texture.prepare(frame, 1, upload));
    RDP_ASSERT_EQ(upload.dirtyX, 4479);
    RDP_ASSERT_EQ(upload.dirtyY, 2);
    RDP_ASSERT_EQ(upload.data[upload.size - 4], 33);
    RDP_ASSERT(texture.prepare(frame, 2, upload));
    RDP_ASSERT_EQ(upload.dirtyX, -1);
    frame.width = 1920;
    RDP_ASSERT(texture.prepare(frame, 2, upload));
    RDP_ASSERT(upload.data == frame.data);
}

RDP_TEST_CASE(vnc_selected_screen_requests_pixels_at_its_original_origin) {
    const auto req = VncRfbProtocol::buildFramebufferUpdateRequest(true, 3840, 2160, 4608, 110);
    const std::vector<uint8_t> expected{3, 1, 18, 0, 0, 110, 15, 0, 8, 112};
    RDP_ASSERT(req == expected);
    const auto encodings = VncRfbProtocol::buildSetEncodings("auto", false);
    RDP_ASSERT_EQ(encodings[3], 7);
    for (size_t i = 4; i < encodings.size(); i += 4) {
        RDP_ASSERT(!(encodings[i] == 0 && encodings[i+1] == 0 && encodings[i+2] == 0 && encodings[i+3] == 1));
    }
}

RDP_TEST_CASE(vnc_automatic_1440p_texture_preserves_single_pixel_text_strokes) {
    VideoFrame src{}, upload{};
    src.width = 2560;
    src.height = 1440;
    src.stride = src.width * 4;
    std::vector<uint8_t> pixels(static_cast<size_t>(src.stride) * src.height, 0);
    const size_t start = 721 * src.stride + 137 * 4;
    pixels[start] = 255;
    pixels[start + 8] = 255;
    src.data = pixels.data();
    src.size = pixels.size();
    VncTextureFrame texture;
    RDP_ASSERT(texture.prepare(src, 1, upload));
    RDP_ASSERT_EQ(upload.width, src.width);
    RDP_ASSERT_EQ(upload.height, src.height);
    RDP_ASSERT(upload.data == src.data);
    RDP_ASSERT_EQ(upload.data[start], 255);
    RDP_ASSERT_EQ(upload.data[start + 4], 0);
    RDP_ASSERT_EQ(upload.data[start + 8], 255);
    // Explicit per-screen resolution remains effective, including returning to automatic.
    RDP_ASSERT(texture.prepare(src, 1, upload, 1280, 720));
    RDP_ASSERT_EQ(upload.width, 1280);
    RDP_ASSERT(texture.prepare(src, 1, upload));
    RDP_ASSERT(upload.data == src.data);
}

RDP_TEST_CASE(vnc_only_selected_screen_renders_with_its_output_resolution) {
    VncScreenView view{{12,4,4,1,6,3}, 3, 2, false};
    RDP_ASSERT(!view.acceptsFrame(12,4));
    view.visible = true;
    RDP_ASSERT(view.acceptsFrame(12,4) && !view.acceptsFrame(16,4));
    RDP_ASSERT(view.validOutput());
    std::vector<uint32_t> pixels(48);
    for (size_t i=0; i<pixels.size(); ++i) pixels[i] = i;
    VideoFrame src{}, crop{}, out{};
    src.width=12; src.height=4; src.stride=48;
    src.size=pixels.size()*4; src.data=reinterpret_cast<uint8_t*>(pixels.data());
    VncMainMonitorFrame main;
    VncTextureFrame texture;
    RDP_ASSERT(main.prepare(src,view.region,crop));
    RDP_ASSERT(texture.prepare(crop,1,out,3,2));
    RDP_ASSERT_EQ(out.width,3); RDP_ASSERT_EQ(out.height,2);
    RDP_ASSERT_EQ(out.data[0],16); RDP_ASSERT_EQ(out.data[20],45);
    src.dirtyX=9; src.dirtyY=3; src.dirtyWidth=1; src.dirtyHeight=1;
    pixels[45]=99;
    RDP_ASSERT(main.prepare(src,view.region,crop));
    RDP_ASSERT(texture.prepare(crop,1,out,3,2));
    RDP_ASSERT_EQ(out.dirtyX,2); RDP_ASSERT_EQ(out.dirtyY,1);
    RDP_ASSERT_EQ(out.data[20],99);
}

RDP_TEST_CASE(vnc_native_monitor_uses_full_detail_and_maps_dirty_offsets) {
    std::vector<uint8_t> pixels(12*4*4, 0);
    VideoFrame src, dst;
    src.width=12; src.height=4; src.stride=48; src.size=pixels.size(); src.data=pixels.data();
    VncMonitorRegion main{12,4,4,1,6,3};
    VncMainMonitorFrame texture;
    pixels[(3*12+9)*4]=231;
    RDP_ASSERT(texture.prepare(src, main, dst));
    RDP_ASSERT_EQ(dst.stride, src.stride);
    RDP_ASSERT(dst.data == src.data + src.stride + 4 * 4);
    RDP_ASSERT_EQ(dst.data[2 * dst.stride + 5 * 4], 231);
    src.dirtyX=0; src.dirtyY=0; src.dirtyWidth=2; src.dirtyHeight=2;
    RDP_ASSERT(!texture.prepare(src, main, dst));
    src.dirtyX=8; src.dirtyY=2;
    RDP_ASSERT(texture.prepare(src, main, dst));
    RDP_ASSERT_EQ(dst.dirtyX, 4);
    RDP_ASSERT_EQ(dst.dirtyY, 1);
}

RDP_TEST_CASE(vnc_padded_view_on_last_row_and_native_surface_recovery) {
    std::vector<uint8_t> pixels(12 * 4 * 4);
    VideoFrame desktop, cropped, upload;
    desktop.width = 12; desktop.height = 4; desktop.stride = 48;
    desktop.data = pixels.data(); desktop.size = pixels.size();
    VncMainMonitorFrame monitor;
    VncTextureFrame texture;
    const VncMonitorRegion right{12, 4, 6, 1, 6, 3};
    desktop.dirtyX = 11; desktop.dirtyY = 3;
    desktop.dirtyWidth = desktop.dirtyHeight = 1;
    for (uint64_t surface : {1, 1, 2, 2}) {
        RDP_ASSERT(monitor.prepare(desktop, right, cropped));
        RDP_ASSERT(cropped.data + cropped.size == desktop.data + desktop.size);
        RDP_ASSERT(texture.prepare(cropped, surface, upload));
        // Every invalidation must re-upload all pixels even for an unchanged
        // native-size texture with only one new dirty pixel.
        texture.invalidate();
        RDP_ASSERT(texture.prepare(cropped, surface, upload));
        RDP_ASSERT_EQ(upload.dirtyX, -1);
        RDP_ASSERT_EQ(upload.dirtyWidth, 6);
        RDP_ASSERT(monitor.prepare(desktop, right, cropped));
        RDP_ASSERT(texture.prepare(cropped, surface, upload));
        RDP_ASSERT_EQ(upload.dirtyX, 5);
        RDP_ASSERT_EQ(upload.dirtyY, 2);
    }
    RDP_ASSERT(texture.prepare(cropped, 3, upload));
    RDP_ASSERT_EQ(upload.dirtyX, -1);
    --cropped.size;
    RDP_ASSERT(!texture.prepare(cropped, 3, upload));
    --desktop.size;
    RDP_ASSERT(!monitor.prepare(desktop, right, cropped));
}

RDP_TEST_CASE(vnc_screen_receipts_ignore_retired_selections_and_hidden_windows) {
    VncScreenPresentation state;
    const VncScreenView left{{400, 100, 0, 0, 200, 100}, 0, 0, true};
    VncScreenView right{{400, 100, 200, 0, 200, 100}, 0, 0, true};
    uint64_t old, active;
    RDP_ASSERT(state.select(left, old));
    for (int i = 0; i < 100; ++i) {
        const auto& next = i % 2 == 0 ? right : left;
        RDP_ASSERT(state.select(next, active));
        state.record(old, true);
        state.rejectSelection(old);
        RDP_ASSERT(!state.ready(400, 100));
        RDP_ASSERT(state.snapshot().view.visible);
        state.record(active, true);
        RDP_ASSERT(state.ready(400, 100));
        RDP_ASSERT(!state.ready(600, 100));
        old = active;
    }
    right.visible = false;
    RDP_ASSERT(state.select(right, active));
    state.record(old, true);
    RDP_ASSERT(!state.ready(400, 100));
}

RDP_TEST_CASE(vnc_scoped_copy_needs_current_contiguous_source_pixels) {
    VncCopyRegion cache;
    const VncMonitorRegion region{300, 200, 71, 10, 139, 67};
    cache.select(region, 1);
    cache.mark(96, 8, 80, 69);
    cache.mark(177, 10, 33, 67);
    cache.mark(60, 10, 36, 67);
    RDP_ASSERT(!cache.complete());
    RDP_ASSERT(!cache.containsPixels(175, 60, 3, 1));
    RDP_ASSERT(cache.containsPixels(96, 10, 80, 67));
    cache.mark(176, 10, 1, 67);
    RDP_ASSERT(cache.complete() && cache.containsPixels(71, 10, 139, 67));
    RDP_ASSERT(!cache.containsPixels(70, 10, 139, 67));
    cache.select(region, 2); // Same geometry after unlock or refresh.
    RDP_ASSERT(!cache.containsPixels(71, 10, 1, 1));
    cache.select({}, 3);
    RDP_ASSERT(!cache.overlaps(71, 10, 139, 67));
}

RDP_TEST_CASE(vnc_sparse_updates_clip_each_monitor_and_rebuild_a_changed_texture) {
    std::vector<uint8_t> pixels(64 * 24 * 4);
    VideoFrame src, crop, upload;
    src.width = 64; src.height = 24; src.stride = 256;
    src.data = pixels.data(); src.size = pixels.size();
    const VncMonitorRegion screen{64, 24, 16, 0, 32, 24};
    VncMainMonitorFrame monitor;
    VncTextureFrame texture;
    RDP_ASSERT(monitor.prepare(src, screen, crop));
    RDP_ASSERT(texture.prepare(crop, 1, upload));
    RawFrameDamage changes;
    changes.add({0, 5, 1, 1});
    changes.add({63, 5, 1, 1});
    src.rawDamage = &changes;
    src.dirtyX = 0; src.dirtyY = 5; src.dirtyWidth = 64; src.dirtyHeight = 1;
    RDP_ASSERT(!monitor.prepare(src, screen, crop));
    changes.add({15, 5, 3, 1});
    changes.add({45, 5, 4, 1});
    RDP_ASSERT(monitor.prepare(src, screen, crop));
    RDP_ASSERT(texture.prepare(crop, 1, upload));
    RDP_ASSERT(upload.rawDamage && upload.rawDamage->size() == 2);
    int total = 0;
    for (auto r : *upload.rawDamage) {
        RDP_ASSERT(r.inside(32, 24));
        total += r.area();
    }
    RDP_ASSERT_EQ(total, 5);
    RDP_ASSERT(texture.prepare(crop, 2, upload));
    RDP_ASSERT(!upload.rawDamage && upload.dirtyX < 0);
    RDP_ASSERT(texture.prepare(crop, 2, upload, 16, 12));
    RDP_ASSERT(!upload.rawDamage);
}

RDP_TEST_CASE(vnc_fragmented_damage_remains_bounded_and_covers_every_pixel) {
    RawFrameDamage damage;
    for (int i = 0; i < 70; ++i) damage.add({i * 7, i * 3, 1, 1});
    RDP_ASSERT(damage.size() <= 16);
    for (int i = 0; i < 70; ++i) {
        const RawDamageRect pixel{i * 7, i * 3, 1, 1};
        bool covered = false;
        for (auto region : damage) {
            auto hit = region.intersection(pixel);
            if (hit.w == 1 && hit.h == 1) covered = true;
        }
        RDP_ASSERT(covered);
    }
}

RDP_TEST_CASE(vnc_inflate_reuses_scratch_without_exposing_a_previous_rectangle) {
    z_stream compressor{};
    RDP_ASSERT_EQ(deflateInit(&compressor, Z_BEST_SPEED), Z_OK);
    const std::vector<uint8_t> large(1U<<20, 47), shortTile(4, 19);
    const auto first = deflateSyncFlush(compressor, large);
    const auto second = deflateSyncFlush(compressor, shortTile);
    const auto third = deflateSyncFlush(compressor, large);
    deflateEnd(&compressor);

    std::vector<uint8_t> scratch;
    size_t used = 0;
    std::string error;
    VncRfbProtocol::ZrleInflater stream;
    RDP_ASSERT(stream.inflateInto(first.data(), first.size(), large.size(), scratch, used, error));
    RDP_ASSERT_EQ(used, large.size());
    RDP_ASSERT(std::equal(large.begin(), large.end(), scratch.begin()));
    auto* address = scratch.data();
    RDP_ASSERT(stream.inflateInto(second.data(), second.size(), shortTile.size(), scratch, used, error));
    RDP_ASSERT_EQ(used, shortTile.size());
    RDP_ASSERT(std::equal(shortTile.begin(), shortTile.end(), scratch.begin()));
    RDP_ASSERT_EQ(address, scratch.data());
    RDP_ASSERT_EQ(scratch.size(), large.size());
    // There is space left over from the first rectangle, but this rectangle's
    // declared bound must still apply, including when it is one byte too short.
    RDP_ASSERT(!stream.inflateInto(third.data(), third.size(), large.size()-1, scratch, used, error));
    RDP_ASSERT_EQ(used, size_t{0});
}

RDP_TEST_CASE(vnc_zrle_fragmented_rectangles_preserve_stream_and_enforce_total_bound) {
    z_stream compressor{};
    RDP_ASSERT_EQ(deflateInit(&compressor, Z_BEST_SPEED), Z_OK);
    const std::vector<uint8_t> pixels(1U << 20, 73);
    const auto first = deflateSyncFlush(compressor, pixels);
    const auto second = deflateSyncFlush(compressor, pixels);
    deflateEnd(&compressor);
    VncRfbProtocol::ZrleInflater inflater;
    std::string error;
    size_t used = 0;
    std::vector<uint8_t> scratch;
    RDP_ASSERT(inflater.appendRectanglePart(first.data(), 1, pixels.size(), scratch, used, false, error));
    RDP_ASSERT(inflater.appendRectanglePart(first.data()+1, first.size()-5, pixels.size(), scratch, used, false, error));
    RDP_ASSERT(inflater.appendRectanglePart(first.data()+first.size()-4, 4, pixels.size(), scratch, used, true, error));
    RDP_ASSERT_EQ(used, pixels.size());
    RDP_ASSERT(std::equal(pixels.begin(), pixels.end(), scratch.begin()));
    used = 0;
    const auto half = second.size()/2;
    RDP_ASSERT(inflater.appendRectanglePart(second.data(), half, pixels.size()-1, scratch, used, false, error));
    RDP_ASSERT(!inflater.appendRectanglePart(second.data()+half, second.size()-half, pixels.size()-1, scratch, used, true, error));
    RDP_ASSERT_EQ(used, size_t{0});
    VncRfbProtocol::ZrleInflater truncated;
    RDP_ASSERT(truncated.appendRectanglePart(first.data(), first.size()-4, pixels.size(), scratch, used, false, error));
    RDP_ASSERT(!truncated.appendRectanglePart(first.data()+first.size()-4, 3, pixels.size(), scratch, used, true, error));
    RDP_ASSERT_EQ(used, size_t{0});
}
