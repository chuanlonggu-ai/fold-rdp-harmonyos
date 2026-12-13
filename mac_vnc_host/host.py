"""Foreground TLS endpoint for one local Mac Screen Sharing connection per viewer."""

import argparse
import asyncio
import ctypes
import ipaddress
import ssl
import struct
import zlib
from pathlib import Path

RAW, COPY, ZRLE = 0, 1, 16
CURSOR, DESKTOP, EXT_DESKTOP, LAST = -239, -223, -308, -224
SUPPORTED = {RAW, COPY, ZRLE, CURSOR, DESKTOP, EXT_DESKTOP, LAST}
LIMIT = 64 * 1024 * 1024


def check(condition, message):
    if not condition:
        raise ValueError(message)


async def blob(reader, size, limit=LIMIT):
    check(size <= limit, "RFB field exceeds size limit")
    return await reader.readexactly(size)


async def put(writer, data):
    writer.write(data)
    await writer.drain()


class PixelFormat:
    def __init__(self, wire):
        bits, depth, big, true, r, g, b, rs, gs, bs = struct.unpack("!4B3H3B3x", wire)
        check(
            bits in (8, 16, 32) and 0 < depth <= bits and true and big < 2,
            "Unsupported pixel format",
        )
        self.wire = wire
        self.bytes = bits // 8
        mask = (r << rs) | (g << gs) | (b << bs)
        check(0 < mask < 1 << bits, "Invalid pixel format")
        self.compact = self.bytes
        self.skip = 0
        if bits == 32 and depth <= 24 and (mask <= 0xFFFFFF or mask & 0xFF == 0):
            self.compact = 3
            self.skip = int(bool(big)) if mask <= 0xFFFFFF else int(not big)


class Encoder:
    def __init__(self, library):
        self.library = library
        self.inflate = zlib.decompressobj()
        self.deflate = zlib.compressobj(1)

    def encode(self, kind, payload, w, h, fmt):
        if kind == RAW:
            if len(payload) <= 32:
                return RAW, payload
            count = ((w + 63) // 64) * ((h + 63) // 64)
            capacity = min(LIMIT, w * h * fmt.compact + count)
            out = ctypes.create_string_buffer(capacity)
            used = self.library.fold_pack_raw(
                payload, len(payload), w, h, fmt.bytes, fmt.compact, fmt.skip, out, capacity
            )
            if used == 0:
                # Raw remains legal if the equivalent inflated ZRLE exceeds the viewer's limit.
                return RAW, payload
            result = ctypes.string_at(out, used)
        else:
            tiles = ((w + 63) // 64) * ((h + 63) // 64)
            bound = min(LIMIT, w * h * (fmt.compact + 1) + tiles * (1 + 127 * fmt.compact))
            data = self.inflate.decompress(payload, bound + 1)
            check(
                0 < len(data) <= bound
                and not self.inflate.unconsumed_tail
                and not self.inflate.unused_data
                and not self.inflate.eof,
                "Invalid ZRLE stream",
            )
            out = ctypes.create_string_buffer(len(data))
            used = self.library.fold_repack_tiles(data, len(data), w, h, fmt.compact, out)
            check(used > 0, "Invalid ZRLE tiles")
            result = ctypes.string_at(out, used)
        packed = self.deflate.compress(result) + self.deflate.flush(zlib.Z_SYNC_FLUSH)
        return ZRLE, struct.pack("!I", len(packed)) + packed


async def authenticate(client, viewer, server, mac, local_test):
    # Pass through the target's own challenge and result once per connection.
    # No desktop or input bytes enter the relay until the local Mac accepts the viewer.
    greet = await server.readexactly(12)
    check(greet.startswith(b"RFB 003.") and greet.endswith(b"\n"), "Invalid Mac VNC greeting")
    await put(viewer, greet)
    version = await client.readexactly(12)
    check(
        version in (b"RFB 003.003\n", b"RFB 003.007\n", b"RFB 003.008\n"), "Unsupported RFB version"
    )
    await put(mac, version)
    if version == b"RFB 003.003\n":
        wire = await server.readexactly(4)
        selected = int.from_bytes(wire, "big")
        if selected != 2 and not (local_test and selected == 1):
            reason = b"Enable VNC password authentication in Mac Screen Sharing"
            await put(viewer, bytes(4) + struct.pack("!I", len(reason)) + reason)
            raise ValueError("Mac VNC password authentication required")
        await put(viewer, wire)
    else:
        count = (await server.readexactly(1))[0]
        check(0 < count <= 64, "Mac VNC did not offer authentication")
        offered = await server.readexactly(count)
        allowed = bytes(x for x in offered if x == 2 or (local_test and x == 1))
        if not allowed:
            reason = b"Enable VNC password authentication in Mac Screen Sharing"
            await put(viewer, bytes(1) + struct.pack("!I", len(reason)) + reason)
            raise ValueError("Mac VNC password authentication required")
        await put(viewer, bytes([len(allowed)]) + allowed)
        selected = (await client.readexactly(1))[0]
        check(selected in allowed, "Invalid security selection")
        await put(mac, bytes([selected]))
    if selected == 2:
        await put(viewer, await server.readexactly(16))
        await put(mac, await client.readexactly(16))
    if selected == 2 or version == b"RFB 003.008\n":
        status = await server.readexactly(4)
        await put(viewer, status)
        if status != bytes(4):
            if version == b"RFB 003.008\n":
                await put(viewer, struct.pack("!I", 21) + b"Authentication failed")
            raise ValueError("Mac rejected the viewer")
    await put(mac, await client.readexactly(1))
    header = await server.readexactly(24)
    name = await blob(server, int.from_bytes(header[20:24], "big"), 65536)
    await put(viewer, header + name)
    return PixelFormat(header[4:20])


class Session:
    def __init__(self, fmt, library):
        self.fmt = fmt
        self.encoder = Encoder(library)
        self.zrle = False
        self.started = False
        self.request_region = None
        self.deferred_request = None

    def request(self, message):
        # RFB permits one update to satisfy multiple requests for the same
        # rectangle. Keep one unsent incremental at the Mac, where new input
        # can still overtake it. Explicit repairs and screen changes go through.
        region = message[2:]
        if message[1] and self.request_region == region:
            self.deferred_request = message
            return False
        self.deferred_request = None
        self.request_region = region
        return True

    async def completed(self, mac):
        self.request_region = None
        deferred, self.deferred_request = self.deferred_request, None
        if deferred is not None:
            self.request_region = deferred[2:]
            await put(mac, deferred)

    async def inputs(self, source, target):
        while True:
            kind = (await source.readexactly(1))[0]
            if kind == 0:
                body = await source.readexactly(19)
                # The Fold viewer establishes a new RFB session for colour-depth changes.
                check(
                    not self.started or body[3:] == self.fmt.wire,
                    "Reconnect to change colour depth",
                )
                self.fmt = PixelFormat(body[3:])
            elif kind == 2:
                header = await source.readexactly(3)
                count = int.from_bytes(header[1:], "big")
                check(count <= 1024, "Too many encodings")
                values = struct.unpack(f"!{count}i", await source.readexactly(4 * count))
                values = [v for v in values if v in SUPPORTED]
                self.zrle = ZRLE in values
                body = struct.pack("!BH", 0, len(values)) + b"".join(
                    struct.pack("!i", v) for v in values
                )
            elif kind in (3, 4, 5):
                body = await source.readexactly({3: 9, 4: 7, 5: 5}[kind])
                if kind == 3:
                    self.started = True
                    if not self.request(bytes([kind]) + body):
                        continue
            elif kind == 6:
                header = await source.readexactly(7)
                body = header + await blob(source, int.from_bytes(header[3:], "big"), 1024 * 1024)
            else:
                raise ValueError("Unsupported viewer message")
            await put(target, bytes([kind]) + body)

    async def updates(self, source, target, mac):
        while True:
            op = (await source.readexactly(1))[0]
            if op == 2:
                await put(target, bytes([op]))
                continue
            if op == 3:
                header = await source.readexactly(7)
                await put(
                    target,
                    bytes([op])
                    + header
                    + await blob(source, int.from_bytes(header[3:], "big"), 1024 * 1024),
                )
                continue
            check(op == 0, "Unsupported Mac server message")
            header = await source.readexactly(3)
            await put(target, bytes([op]) + header)
            for i in range(int.from_bytes(header[1:], "big")):
                rect = await source.readexactly(12)
                _, _, w, h, kind = struct.unpack("!4Hi", rect)
                if kind == LAST:
                    await put(target, rect)
                    break
                check(i < 4096, "Too many rectangles")
                if kind in (RAW, ZRLE):
                    check(
                        w <= 16384 and h <= 16384 and 0 < w * h <= 24 * 1024 * 1024,
                        "Oversize pixel rectangle",
                    )
                    size = (
                        w * h * self.fmt.bytes
                        if kind == RAW
                        else int.from_bytes(await source.readexactly(4), "big")
                    )
                    payload = await blob(
                        source, size, 24 * 1024 * 1024 * self.fmt.bytes if kind == RAW else LIMIT
                    )
                    if self.zrle:
                        kind, payload = await asyncio.to_thread(
                            self.encoder.encode, kind, payload, w, h, self.fmt
                        )
                    else:
                        check(kind == RAW, "Unnegotiated ZRLE")
                    rect = rect[:8] + struct.pack("!i", kind)
                elif kind == COPY:
                    payload = await source.readexactly(4)
                elif kind == CURSOR:
                    payload = await blob(source, w * h * self.fmt.bytes + ((w + 7) // 8) * h)
                elif kind == EXT_DESKTOP:
                    extra = await source.readexactly(4)
                    payload = extra + await source.readexactly(extra[0] * 16)
                elif kind == DESKTOP:
                    payload = b""
                else:
                    raise ValueError("Unnegotiated rectangle type")
                await put(target, rect + payload)
            await self.completed(mac)


async def make_listener(args, *, local_fixture=False):
    ip = ipaddress.ip_address(args.bind)
    check(0 <= args.port <= 65535 and 1 <= args.mac_port <= 65535, "Invalid TCP port")
    check(
        not (str(ip) == "127.0.0.1" and args.port == args.mac_port),
        "Local target is the relay itself",
    )
    check(not ip.is_unspecified and not ip.is_multicast, "Choose one interface address")
    check(not local_fixture or ip.is_loopback, "Password-free test endpoint must be loopback")
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.minimum_version = ssl.TLSVersion.TLSv1_2
    tls.load_cert_chain(args.cert, args.key)
    tls.set_alpn_protocols(["fold-rfb/1"])
    library = ctypes.CDLL(str(Path(args.library).resolve()))
    library.fold_repack_tiles.argtypes = [
        ctypes.c_void_p,
        ctypes.c_size_t,
        ctypes.c_uint,
        ctypes.c_uint,
        ctypes.c_uint,
        ctypes.c_void_p,
    ]
    library.fold_repack_tiles.restype = ctypes.c_size_t
    library.fold_pack_raw.argtypes = [
        ctypes.c_void_p,
        ctypes.c_size_t,
        ctypes.c_uint,
        ctypes.c_uint,
        ctypes.c_uint,
        ctypes.c_uint,
        ctypes.c_uint,
        ctypes.c_void_p,
        ctypes.c_size_t,
    ]
    library.fold_pack_raw.restype = ctypes.c_size_t
    active = False

    async def serve(client, viewer):
        nonlocal active
        if active:
            viewer.close()
            return
        active = True
        mac = None
        jobs = []
        try:
            server, mac = await asyncio.wait_for(
                asyncio.open_connection("127.0.0.1", args.mac_port), 5
            )
            fmt = await asyncio.wait_for(
                authenticate(client, viewer, server, mac, local_fixture), 30
            )
            protocol = viewer.get_extra_info("ssl_object").selected_alpn_protocol()
            print("VNC session ready", protocol or "RFB over TLS", flush=True)
            session = Session(fmt, library)
            jobs = [
                asyncio.create_task(session.inputs(client, mac)),
                asyncio.create_task(session.updates(server, viewer, mac)),
            ]
            done, _ = await asyncio.wait(jobs, return_when=asyncio.FIRST_COMPLETED)
            for task in done:
                task.result()
        except (OSError, EOFError, ValueError, asyncio.TimeoutError, zlib.error) as e:
            print("Session ended:", type(e).__name__, flush=True)
        finally:
            for task in jobs:
                task.cancel()
            await asyncio.gather(*jobs, return_exceptions=True)
            for writer in [mac, viewer]:
                if writer:
                    writer.close()
            active = False

    return await asyncio.start_server(
        serve, str(ip), args.port, ssl=tls, ssl_handshake_timeout=8, backlog=4
    )


async def run(args, *, local_fixture=False):
    listener = await make_listener(args, local_fixture=local_fixture)
    print("Listening", args.bind, args.port, flush=True)
    async with listener:
        await listener.serve_forever()


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=5950)
    parser.add_argument("--mac-port", type=int, default=5900)
    parser.add_argument("--cert", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--library", default=Path(__file__).with_name("libfoldtiles.dylib"))
    return parser.parse_args()


if __name__ == "__main__":
    try:
        asyncio.run(run(arguments()))
    except KeyboardInterrupt:
        pass
