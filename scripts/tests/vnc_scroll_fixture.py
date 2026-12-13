"""Loopback-only TLS VNC desktop for measuring native-size text, scrolling and click feedback.

Requires Pillow. Supply a test certificate and its key. Each left click alternates a
magenta/green marker below the scrolling region. WINDOW measures server update
intervals; compare client screenshots or HUD counts for presentation.
"""
import argparse
from functools import lru_cache
import socket
import ssl
import struct
import time
from pathlib import Path
import zlib

from PIL import Image, ImageChops, ImageDraw, ImageFont

WIDTH, HEIGHT = 2560, 1440
RGB888 = struct.pack("!4B3H3B3x", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0)
RGB565 = struct.pack("!4B3H3B3x", 16, 16, 0, 1, 31, 63, 31, 11, 5, 0)
RGB332 = struct.pack("!4B3H3B3x", 8, 8, 0, 1, 7, 7, 3, 5, 2, 0)
FULL = (0, 0, WIDTH, HEIGHT)
SCROLL = [(0, 0, 1280, 960), (1280, 0, 1280, 960)]
MARKER = (1500, 1040, 128, 96)


def read_exact(stream, length):
    data = bytearray()
    while len(data) < length:
        chunk = stream.recv(length - len(data))
        if not chunk:
            raise EOFError
        data.extend(chunk)
    return bytes(data)


def pixel(fmt, rgb):
    r, g, b = rgb
    if fmt == RGB888:
        return bytes((b, g, r, 0))
    if fmt == RGB565:
        return struct.pack("<H", ((r * 31 // 255) << 11) | ((g * 63 // 255) << 5) | (b * 31 // 255))
    if fmt == RGB332:
        return bytes((((r * 7 // 255) << 5) | ((g * 7 // 255) << 2) | (b * 3 // 255),))
    raise ValueError(f"unexpected pixel format {fmt.hex()}")


def scroll_tiles(font):
    desktop = Image.new("L", (WIDTH, HEIGHT), 235)
    draw = ImageDraw.Draw(desktop)
    for y in range(80, 1360, 50):
        draw.text((150, y), "Fold S  |  Native resolution 2560 x 1440  |  0123456789", font=font, fill=20)
        for x in range(1300, 2000, 4):
            draw.line((x, y, x, y + 18), fill=20)

    @lru_cache(maxsize=24)
    def tiles(fmt, bounds, phase):
        x, y, w, h = bounds
        region = ImageChops.offset(desktop, 0, phase * 12).crop((x, y, x + w, y + h))
        channels = min(fmt[0] // 8, 3)
        palette = [pixel(fmt, (gray, gray, gray)) for gray in range(256)]
        planes = [region.point([p[c] for p in palette]) for c in range(channels)]
        wire = planes[0] if channels == 1 else Image.merge("RGB" if channels == 3 else "LA", planes)
        data = bytearray()
        for row in range(0, h, 64):
            for col in range(0, w, 64):
                data.append(0)  # ZRLE raw tile, no palette
                data.extend(wire.crop((col, row, min(w, col + 64), min(h, row + 64))).tobytes())
        return bytes(data)

    return tiles


def rectangle(bounds, encoding):
    return struct.pack("!4Hi", *bounds, encoding)


def intersect(a, b):
    x, y = max(a[0], b[0]), max(a[1], b[1])
    w, h = min(a[0]+a[2], b[0]+b[2])-x, min(a[1]+a[3], b[1]+b[3])-y
    return (x, y, w, h) if w > 0 and h > 0 else None


def run_session(stream, tiles, delay, offer_scroll_copy=False, mbps=0, marker_period_frames=0, show_counter=False, repair_trigger=None, on_update=None, authenticate=None):
    stream.settimeout(45)
    stream.sendall(b"RFB 003.008\n")
    if read_exact(stream, 12) != b"RFB 003.008\n":
        raise ValueError("fixture expects RFB 3.8")
    if authenticate is None:
        stream.sendall(bytes((1, 1)))
        if read_exact(stream, 1) != bytes((1,)):
            raise ValueError("unexpected security selection")
        stream.sendall(bytes(4))
    else:
        authenticate(stream)
    read_exact(stream, 1)
    fmt = RGB888
    stream.sendall(struct.pack("!2H", WIDTH, HEIGHT) + fmt + struct.pack("!I", 6) + b"FoldQA")
    layout = rectangle(FULL, -308) + bytes((1, 0, 0, 0)) + struct.pack("!I4HI", 1, *FULL, 0)
    compressor = zlib.compressobj(1)
    first, pressed, count, clicks = True, False, 0, 0
    last_marker = None
    times = []
    copy_supported = False
    previous_phase = None
    background_phase = counter_value = 0
    window_bytes = copies = 0
    previous_token = repair_trigger.read_text().strip() if repair_trigger else ""
    waiting_for_repair = False
    while True:
        opcode = read_exact(stream, 1)[0]
        if opcode == 0:
            fmt = read_exact(stream, 19)[3:]
            pixel(fmt, (0, 0, 0))
            print(f"RFB SetPixelFormat bits={fmt[0]} depth={fmt[1]}", flush=True)
        elif opcode == 2:
            _, encodings = struct.unpack("!BH", read_exact(stream, 3))
            values = struct.unpack(f"!{encodings}i", read_exact(stream, encodings * 4))
            copy_supported = 1 in values
        elif opcode == 3:
            request_started = time.monotonic()
            incremental, x, y, w, h = struct.unpack("!B4H", read_exact(stream, 9))
            bounds = (x, y, w, h)
            if not w or not h or intersect(bounds, FULL) != bounds:
                raise ValueError("request outside the test desktop")
            # Model a lost damage notification at a *message boundary*. A fresh
            # full request for the selected screen repairs it. No payload is
            # dropped mid-stream, and the input direction remains available.
            if repair_trigger:
                token = repair_trigger.read_text().strip()
                if token and token != previous_token:
                    previous_token = token
                    waiting_for_repair = True
                    print(f"FAULT lost-damage start {time.time():.6f}", flush=True)
                if waiting_for_repair:
                    if incremental or bounds != FULL:
                        if not incremental:
                            print(f"FAULT saw narrow refresh {time.time():.6f}", flush=True)
                        continue
                    waiting_for_repair = False
                    print(f"FAULT selected-screen repair {time.time():.6f}", flush=True)
            chunks = [layout] if first else []
            parts = SCROLL if incremental and bounds == FULL else [bounds]
            phase = count % 6
            delta = 0 if previous_phase is None else (phase - previous_phase) * 12
            if offer_scroll_copy and copy_supported and incremental and bounds == FULL and delta:
                source_y, target_y = max(0, -delta), max(0, delta)
                height = 960 - abs(delta)
                chunks.append(rectangle((0, target_y, WIDTH, height), 1) + struct.pack("!HH", 0, source_y))
                exposed_y = 0 if delta > 0 else height
                parts = [(0, exposed_y, WIDTH, abs(delta))]
                copies += 1
            focus = bounds not in (FULL, (0, 0, 1, 1))
            if focus:
                # A subregion reads the same live desktop. Do not advance the
                # background animation, forget damage outside it or copy a
                # stale overlay into the next full-screen update.
                parts = [r for r in (intersect(bounds, (0, 0, WIDTH, 960)),
                                     intersect(bounds, (0, 960, WIDTH, HEIGHT-960))) if r]
            elif bounds == FULL and not incremental:
                background_phase = phase
            for part in parts:
                painted_phase = phase
                if focus:
                    painted_phase = (previous_phase or 0) if part[1] < 960 else background_phase
                payload = compressor.compress(tiles(fmt, part, painted_phase)) + compressor.flush(zlib.Z_SYNC_FLUSH)
                chunks.append(rectangle(part, 16) + struct.pack("!I", len(payload)) + payload)
            marker_phase = count // marker_period_frames if marker_period_frames else clicks
            marker_rect = intersect(bounds, MARKER)
            if marker_rect and (focus or marker_phase != last_marker or not incremental):
                color = (0, 255, 0) if marker_phase % 2 else (255, 0, 255)
                chunks.append(rectangle(marker_rect, 0) + pixel(fmt, color) * (marker_rect[2] * marker_rect[3]))
                if bounds == FULL:
                    last_marker = marker_phase
            counter_rect = intersect(bounds, (1500, 1158, 128, 20))
            if show_counter and counter_rect:
                if bounds == FULL:
                    counter_value = count
                # A display observer reads eight bits below the click marker.
                # This counts visible transitions even if the client coalesces updates.
                bits = b"".join(pixel(fmt, (255,)*3 if counter_value & (1 << i) else (0,)*3) * 16
                                for i in range(8))
                cx, _, cw, ch = counter_rect
                step = fmt[0] // 8
                row = bits[(cx-1500)*step:(cx-1500+cw)*step]
                chunks.append(rectangle(counter_rect, 0) + row * ch)
            time.sleep(delay)
            message = struct.pack("!BBH", 0, 0, len(chunks)) + b"".join(chunks)
            if mbps > 0:
                started = time.monotonic()
                for pos in range(0, len(message), 16384):
                    end = min(len(message), pos + 16384)
                    time.sleep(max(0, started + end * 8 / (mbps * 1e6) - time.monotonic()))
                    stream.sendall(message[pos:end])
            else:
                stream.sendall(message)
            if focus:
                print(f"subregion {bounds} bytes={len(message)} finished={time.time():.6f}", flush=True)
            if on_update is not None:
                on_update(bool(incremental), len(message), (time.monotonic() - request_started) * 1000)
            if bounds == FULL:
                previous_phase = phase
            first = False
            if bounds == FULL and incremental:
                count += 1
                window_bytes += len(message)
                times.append(time.monotonic())
                if len(times) == 91:
                    intervals = sorted((b - a) * 1000 for a, b in zip(times, times[1:]))
                    print(f"WINDOW {90 / (times[-1] - times[0]):.2f} fps, p95 interval ms {intervals[85]:.2f}", flush=True)
                    print(f"payload {window_bytes} bytes; copies {copies}", flush=True)
                    window_bytes = copies = 0
                    times = times[-1:]
        elif opcode == 5:
            mask, _, _ = struct.unpack("!BHH", read_exact(stream, 5))
            down = bool(mask & 1)
            if down and not pressed:
                clicks += 1
                print(f"click {clicks} at {time.time():.6f}", flush=True)
            pressed = down
        elif opcode == 4:
            read_exact(stream, 7)
        elif opcode == 6:
            length = int.from_bytes(read_exact(stream, 7)[3:], "big")
            if length > 1024 * 1024:
                raise ValueError("fixture clipboard limit exceeded")
            read_exact(stream, length)
        else:
            raise ValueError(f"unexpected client opcode {opcode}")


if __name__ == "__main__":
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("--cert", required=True)
    args.add_argument("--key", required=True)
    args.add_argument("--port", type=int, default=15929)
    args.add_argument("--delay-ms", type=float, default=32)
    args.add_argument("--font", help="optional TrueType font for the test text")
    args.add_argument("--scroll-copy", action="store_true", help="use negotiated CopyRect for the same scrolling pixels")
    args.add_argument("--mbps", type=float, default=0, help="limit outbound payload Mbit/s (0 is unlimited)")
    args.add_argument("--marker-period-frames", type=int, default=0,
                      help="alternate the marker every N frames to verify a live desktop after reconnect (0 uses clicks)")
    args.add_argument("--frame-counter", action="store_true", help="paint a visible 8-bit frame number")
    args.add_argument("--repair-trigger", type=Path,
                      help="local token file; changing it withholds incremental updates until a full refresh")
    options = args.parse_args()
    if options.marker_period_frames < 0:
        args.error("--marker-period-frames must be nonnegative")
    if not 0 <= options.mbps <= 10000:
        args.error("--mbps must be between 0 and 10000")
    if not 0 <= options.delay_ms <= 10000:
        args.error("--delay-ms must be between 0 and 10000")
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(options.cert, options.key)
    with socket.create_server(("127.0.0.1", options.port)) as server:
        print("listening on loopback", server.getsockname()[1], flush=True)
        tiles = scroll_tiles(ImageFont.truetype(options.font, 22) if options.font else ImageFont.load_default())
        while True:
            peer, _ = server.accept()
            with peer:
                try:
                    peer.settimeout(10)
                    with context.wrap_socket(peer, server_side=True) as tls:
                        run_session(tls, tiles, options.delay_ms / 1000, options.scroll_copy, options.mbps,
                                    options.marker_period_frames, options.frame_counter, options.repair_trigger)
                except (EOFError, OSError, ValueError) as err:
                    print("session ended", type(err).__name__, str(err), flush=True)
