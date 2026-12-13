"""Loopback-only TLS fixture for sparse updates and silent-peer recovery.

A synthetic 2560x1440 desktop alternates a visible marker at the end of each
group. In fragmented mode four distant 32x16 regions arrive as 2,048 ordered
raw rectangles. Sparse mode sends the same four regions as lossless ZRLE.
Broad mode repaints the full background before drawing those regions and the marker.
Pointer mode echoes the number of distinct pointer positions as an eight-bit visible marker.
With --quiet-after, keep the socket open and acknowledge only full requests.
With --silent-after, stop answering all requests, without closing the socket.
"""
import argparse
import math
import socket
import ssl
import struct
import time
import zlib

from vnc_scroll_fixture import FULL, HEIGHT, MARKER, RGB888, WIDTH, pixel, read_exact, rectangle

REGIONS = [(4, 4, 32, 16), (2500, 4, 32, 16), (4, 1390, 32, 16), (2500, 1390, 32, 16)]


def serve(stream, options):
    stream.sendall(b"RFB 003.008\n")
    assert read_exact(stream, 12) == b"RFB 003.008\n"
    stream.sendall(bytes([1, 1]))
    assert read_exact(stream, 1) == b"\x01"
    stream.sendall(bytes(4))
    read_exact(stream, 1)
    stream.sendall(struct.pack("!2H", WIDTH, HEIGHT) + RGB888 + struct.pack("!I", 6) + b"FoldQA")
    layout = rectangle(FULL, -308) + bytes([1, 0, 0, 0]) + struct.pack("!I4HI", 1, *FULL, 0)
    compressor = zlib.compressobj(1)
    fmt, first, tick, quiet_logged, silent_logged = RGB888, True, 0, False, False
    def solid(bounds, color):
        tiles = math.ceil(bounds[2] / 64) * math.ceil(bounds[3] / 64)
        palette = pixel(fmt, color)[:min(3, fmt[0] // 8)]
        payload = compressor.compress((bytes([1]) + palette) * tiles) + compressor.flush(zlib.Z_SYNC_FLUSH)
        return rectangle(bounds, 16) + struct.pack("!I", len(payload)) + payload

    # Prepare fragmented wire data outside the measured interval.
    cached = {}
    pointer_position = None
    pointer_count = 0
    painted_count = -1
    while True:
        opcode = read_exact(stream, 1)[0]
        if opcode == 0:
            fmt = read_exact(stream, 19)[3:]
            cached.clear()
        elif opcode == 2:
            count = int.from_bytes(read_exact(stream, 3)[1:], "big")
            read_exact(stream, count * 4)
        elif opcode == 4:
            read_exact(stream, 7)
        elif opcode == 5:
            mask, x, y = struct.unpack("!BHH", read_exact(stream, 5))
            if options.mode == "pointer":
                if (x, y) != pointer_position:
                    pointer_position = (x, y)
                    pointer_count += 1
                print("pointer", time.monotonic(), pointer_count, mask, x, y, flush=True)
        elif opcode == 3:
            inc, x, y, w, h = struct.unpack("!B4H", read_exact(stream, 9))
            bounds = x, y, w, h
            assert bounds in (FULL, (0, 0, 1, 1))
            now = time.time()
            print("request", tick, now, inc, bounds, flush=True)
            if options.silent_after and tick >= options.silent_after:
                if not silent_logged:
                    print("silent", now, flush=True)
                    silent_logged = True
                continue
            if options.quiet_after and tick >= options.quiet_after:
                if not quiet_logged:
                    print("quiet", now, flush=True)
                    quiet_logged = True
                if inc:
                    continue
            chunks = [layout] if first else []
            first = False
            marker = (0, 255, 0) if options.mode != "pointer" and tick % 2 else (255, 0, 255)
            color = (32, 192, 232) if tick % 2 else (232, 192, 32)
            if not inc:
                chunks.append(solid(bounds, (25, 33, 40)))
                if bounds == FULL:
                    chunks.append(solid(MARKER, marker))
            elif bounds != FULL:
                chunks.append(solid(bounds, color))
            elif options.mode == "fragmented":
                key = tick % 2
                if key not in cached:
                    packed = pixel(fmt, color)
                    cached[key] = [rectangle((x+dx, y+dy, 1, 1), 0) + packed
                                   for x,y,w,h in REGIONS for dy in range(h) for dx in range(w)]
                chunks.extend(cached[key])
                chunks.append(rectangle(MARKER, 0) + pixel(fmt, marker) * (MARKER[2]*MARKER[3]))
            elif options.mode != "pointer":
                if options.mode == "broad":
                    chunks.append(solid(FULL, (25, 33, 40)))
                chunks.extend(solid(r, color) for r in REGIONS)
                chunks.append(solid(MARKER, marker))
            if options.mode == "pointer" and bounds == FULL and (not inc or painted_count != pointer_count):
                bits = b"".join(pixel(fmt, (255,) * 3 if pointer_count & (1 << i) else (0,) * 3) * 16
                                for i in range(8))
                chunks.append(rectangle((1500, 1158, 128, 20), 0) + bits * 20)
                painted_count = pointer_count
            packet = struct.pack("!BBH", 0, 0, len(chunks)) + b"".join(chunks)
            if inc:
                time.sleep(options.interval_ms / 1000)
            print("send", tick, time.time(), int(inc), int(tick % 2), len(packet), flush=True)
            stream.sendall(packet)
            if inc:
                tick += 1
        else:
            raise ValueError(f"Unexpected client message {opcode}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cert", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--mode", choices=["sparse", "fragmented", "broad", "pointer"], default="sparse")
    parser.add_argument("--port", type=int, default=15929)
    parser.add_argument("--interval-ms", type=int, default=100)
    parser.add_argument("--quiet-after", type=int)
    parser.add_argument("--silent-after", type=int)
    options = parser.parse_args()
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(options.cert, options.key)
    with socket.create_server(("127.0.0.1", options.port)) as listener:
        print("listening", flush=True)
        while True:
            connection, _ = listener.accept()
            connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            try:
                with context.wrap_socket(connection, server_side=True) as stream:
                    serve(stream, options)
            except (EOFError, OSError):
                print("closed", time.time(), flush=True)
