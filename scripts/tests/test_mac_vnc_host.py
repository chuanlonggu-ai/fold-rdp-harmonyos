"""Protocol and lossless encoding tests for the optional Mac VNC relay."""

import asyncio
import ctypes
import importlib.util
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import unittest
import zlib

from vnc_scroll_fixture import RGB332, RGB565, RGB888

HOST = Path(__file__).resolve().parents[2] / "mac_vnc_host"
spec = importlib.util.spec_from_file_location("fold_vnc_host", HOST / "host.py")
host = importlib.util.module_from_spec(spec)
spec.loader.exec_module(host)


class TileTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        path = Path(cls.temp.name) / "tiles.dylib"
        subprocess.run(
            ["clang++", "-std=c++17", "-O2", "-shared", "-fPIC", HOST / "tiles.cpp", "-o", path],
            check=True,
        )
        cls.lib = ctypes.CDLL(str(path))
        cls.lib.fold_repack_tiles.argtypes = [
            ctypes.c_void_p,
            ctypes.c_size_t,
            ctypes.c_uint,
            ctypes.c_uint,
            ctypes.c_uint,
            ctypes.c_void_p,
        ]
        cls.lib.fold_repack_tiles.restype = ctypes.c_size_t
        cls.lib.fold_pack_raw.argtypes = [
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
        cls.lib.fold_pack_raw.restype = ctypes.c_size_t

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_multiple_formats_and_connection_scoped_dictionaries(self):
        for wire in (RGB332, RGB565, RGB888):
            fmt = host.PixelFormat(wire)
            size = fmt.compact
            encode = host.Encoder(self.lib)
            upstream = zlib.compressobj(1)
            downstream = zlib.decompressobj()
            # One solid tile, one containing a 256-pixel run, and high entropy.
            rng = random.Random(44)
            for pix in (
                [bytes([8]) * size] * 4096,
                [bytes([7]) * size] * 256 + [bytes([3]) * size] * 3840,
                [rng.getrandbits(8 * size).to_bytes(size, "little") for _ in range(4096)],
            ):
                fragment = upstream.compress(b"\0" + b"".join(pix)) + upstream.flush(
                    zlib.Z_SYNC_FLUSH
                )
                kind, reply = encode.encode(host.ZRLE, fragment, 64, 64, fmt)
                self.assertEqual(kind, host.ZRLE)
                self.assertEqual(int.from_bytes(reply[:4], "big"), len(reply) - 4)
                tile = downstream.decompress(reply[4:])
                mode = tile[0]
                if mode == 0:
                    expected = tile[1:]
                elif mode == 1:
                    expected = tile[1:] * 4096
                else:
                    self.assertEqual(mode, 128)
                    out = bytearray()
                    i = 1
                    while i < len(tile):
                        color = tile[i : i + size]
                        i += size
                        run = 1
                        while tile[i] == 255:
                            run += 255
                            i += 1
                        run += tile[i]
                        i += 1
                        out.extend(color * run)
                    expected = bytes(out)
                self.assertEqual(expected, b"".join(pix))
            sample = bytes(range(fmt.bytes))
            kind, msg = encode.encode(host.RAW, sample * 65, 65, 1, fmt)
            self.assertEqual(
                downstream.decompress(msg[4:]),
                (bytes([1]) + sample[fmt.skip : fmt.skip + size]) * 2,
            )
            raw = bytes(range(2 * fmt.bytes))
            self.assertEqual(encode.encode(host.RAW, raw, 2, 1, fmt), (host.RAW, raw))

    def test_raw_scanlines_preserve_all_colour_channels_and_tile_order(self):
        formats = [
            RGB332,
            RGB565,
            RGB888,
            struct.pack("!4B3H3B3x", 32, 24, 1, 1, 255, 255, 255, 16, 8, 0),
            struct.pack("!4B3H3B3x", 32, 24, 0, 1, 255, 255, 255, 24, 16, 8),
        ]
        width, height = 67, 70
        rng = random.Random(18)
        for wire in formats:
            fmt = host.PixelFormat(wire)
            raw = bytes(rng.getrandbits(8) for _ in range(width * height * fmt.bytes))
            _, message = host.Encoder(self.lib).encode(host.RAW, raw, width, height, fmt)
            packed = zlib.decompressobj().decompress(message[4:])
            expected = bytearray()
            for y in range(0, height, 64):
                for x in range(0, width, 64):
                    expected.append(0)
                    for row in range(y, min(y + 64, height)):
                        for col in range(x, min(x + 64, width)):
                            start = (row * width + col) * fmt.bytes + fmt.skip
                            expected.extend(raw[start : start + fmt.compact])
            self.assertEqual(packed, bytes(expected))

    def test_existing_palette_encoding_survives_repack(self):
        # One packed 2-colour palette followed by a 1-pixel solid edge tile.
        fmt = host.PixelFormat(RGB888)
        data = (
            bytes([2]) + bytes.fromhex("010203aabbcc") + bytes([0x5A]) * 8 + bytes([1, 15, 16, 17])
        )
        compressor = zlib.compressobj()
        request = compressor.compress(data) + compressor.flush(zlib.Z_SYNC_FLUSH)
        _, message = host.Encoder(self.lib).encode(host.ZRLE, request, 65, 1, fmt)
        self.assertEqual(zlib.decompressobj().decompress(message[4:]), data)

    def test_invalid_tiles_are_rejected(self):
        enc = host.Encoder(self.lib)
        upstream = zlib.compressobj()
        buf = upstream.compress(bytes([128, 0, 0, 0, 255, 255])) + upstream.flush(zlib.Z_SYNC_FLUSH)
        with self.assertRaises(ValueError):
            enc.encode(host.ZRLE, buf, 1, 1, host.PixelFormat(RGB888))


class Writer:
    def __init__(self):
        self.wire = bytearray()

    def write(self, data):
        self.wire.extend(data)

    async def drain(self):
        pass


class HandshakeTest(unittest.IsolatedAsyncioTestCase):
    def reader(self, data):
        r = asyncio.StreamReader()
        r.feed_data(data)
        r.feed_eof()
        return r

    async def test_authentication_passes_the_macs_challenge_without_storing_a_password(self):
        greeting = b"RFB 003.889\n"
        for version in (b"RFB 003.003\n", b"RFB 003.007\n", b"RFB 003.008\n"):
            legacy = version.endswith(b".003\n")
            challenge = bytes(range(16))
            response = bytes(reversed(challenge))
            sec = struct.pack("!I", 2) if legacy else bytes([2, 1, 2])
            init = struct.pack("!2H", 400, 300) + RGB888 + struct.pack("!I", 3) + b"Mac"
            mac, viewer = Writer(), Writer()
            await host.authenticate(
                self.reader(version + (b"" if legacy else b"\2") + response + b"\1"),
                viewer,
                self.reader(greeting + sec + challenge + bytes(4) + init),
                mac,
                False,
            )
            self.assertEqual(mac.wire, version + (b"" if legacy else b"\2") + response + b"\1")
            self.assertEqual(
                viewer.wire, greeting + (sec if legacy else b"\1\2") + challenge + bytes(4) + init
            )

    async def test_denied_and_none_never_forward_initialization_or_input(self):
        v = b"RFB 003.008\n"
        for offer, selection, result in [
            (b"\1\1", 1, b""),
            (b"\1\2", 1, b""),
            (b"\1\2", 2, bytes(16) + struct.pack("!I", 1)),
        ]:
            mac = Writer()
            with self.assertRaises(ValueError):
                await host.authenticate(
                    self.reader(v + bytes([selection]) + b"x" * 16 + b"\1" + b"mouse"),
                    Writer(),
                    self.reader(v + offer + result),
                    mac,
                    False,
                )
            self.assertNotIn(b"mouse", mac.wire)


class CaptureOrderTest(unittest.IsolatedAsyncioTestCase):
    async def test_input_precedes_one_deferred_incremental(self):
        s = host.Session(host.PixelFormat(RGB888), None)
        req = struct.pack("!BB4H", 3, 1, 100, 200, 800, 600)
        down = struct.pack("!BBHH", 5, 1, 130, 500)
        r = asyncio.StreamReader()
        r.feed_data(req + req + down + req)
        r.feed_eof()
        mac = Writer()
        with self.assertRaises(asyncio.IncompleteReadError):
            await s.inputs(r, mac)
        self.assertEqual(mac.wire, req + down)
        await s.completed(mac)
        self.assertEqual(mac.wire, req + down + req)

    async def test_full_or_new_screen_supersedes_a_stale_incremental(self):
        s = host.Session(host.PixelFormat(RGB888), None)
        first = struct.pack("!BB4H", 3, 1, 0, 0, 800, 600)
        for replacement in [
            struct.pack("!BB4H", 3, 0, 0, 0, 800, 600),
            struct.pack("!BB4H", 3, 1, 800, 0, 800, 600),
        ]:
            s.request_region = None
            self.assertTrue(s.request(first))
            self.assertFalse(s.request(first))
            self.assertTrue(s.request(replacement))
            mac = Writer()
            await s.completed(mac)
            self.assertEqual(mac.wire, b"")


class TlsRelayTest(unittest.IsolatedAsyncioTestCase):
    async def test_accepted_input_revoked_stream_and_reauthentication(self):
        import argparse
        import ssl

        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        d = Path(temporary.name)
        subprocess.run(
            [
                "/usr/bin/openssl",
                "req",
                "-x509",
                "-newkey",
                "rsa:2048",
                "-nodes",
                "-keyout",
                d / "key",
                "-out",
                d / "cert",
                "-days",
                "1",
                "-subj",
                "/CN=localhost",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=True,
        )
        lib = d / "lib.dylib"
        subprocess.run(
            ["clang++", "-std=c++17", "-O2", "-shared", "-fPIC", HOST / "tiles.cpp", "-o", lib],
            check=True,
        )
        init = struct.pack("!HH", 64, 32) + RGB888 + struct.pack("!I", 3) + b"Mac"
        # Fixed challenge and an independently computed reference for the fixture password.
        challenge = bytes(range(16))
        valid = bytes.fromhex("b6cdfeac10a6a456b5d53a1644a7a475")
        got = asyncio.Queue()
        revoke = asyncio.Event()
        allowed = True

        async def mac(reader, writer):
            try:
                await host.put(writer, b"RFB 003.008\n")
                await reader.readexactly(12)
                await host.put(writer, b"\x02\x01\x02")
                if await reader.readexactly(1) != b"\x02":
                    return
                await host.put(writer, challenge)
                response = await reader.readexactly(16)
                if response != valid or not allowed:
                    await host.put(writer, struct.pack("!II", 1, 0))
                    return
                await host.put(writer, bytes(4))
                await reader.readexactly(1)
                await host.put(writer, init)
                event = await reader.readexactly(6)
                await got.put(event)
                await revoke.wait()
            except asyncio.IncompleteReadError:
                pass
            finally:
                writer.close()

        backend = await asyncio.start_server(mac, "127.0.0.1", 0)
        self.addAsyncCleanup(backend.wait_closed)
        self.addCleanup(backend.close)
        args = argparse.Namespace(
            bind="127.0.0.1",
            port=0,
            mac_port=backend.sockets[0].getsockname()[1],
            cert=d / "cert",
            key=d / "key",
            library=lib,
        )
        server = await host.make_listener(args)
        self.addAsyncCleanup(server.wait_closed)
        self.addCleanup(server.close)
        context = ssl.create_default_context(cafile=str(d / "cert"))
        context.set_alpn_protocols(["fold-rfb/1"])

        async def open_session(response):
            reader, writer = await asyncio.open_connection(
                "127.0.0.1",
                server.sockets[0].getsockname()[1],
                ssl=context,
                server_hostname="localhost",
            )
            self.assertEqual(
                writer.get_extra_info("ssl_object").selected_alpn_protocol(), "fold-rfb/1"
            )
            self.assertEqual(await reader.readexactly(12), b"RFB 003.008\n")
            await host.put(writer, b"RFB 003.008\n")
            self.assertEqual(await reader.readexactly(2), b"\x01\x02")
            await host.put(writer, b"\x02")
            self.assertEqual(await reader.readexactly(16), challenge)
            await host.put(writer, response)
            return reader, writer, await reader.readexactly(4)

        reader, writer, status = await open_session(bytes(16))
        self.assertEqual(int.from_bytes(status, "big"), 1)
        await asyncio.wait_for(reader.read(), 2)
        writer.close()
        self.assertTrue(got.empty())
        reader, writer, status = await open_session(valid)
        self.assertEqual(status, bytes(4))
        await host.put(writer, b"\x01")
        self.assertEqual(await reader.readexactly(len(init)), init)
        event = struct.pack("!BBHH", 5, 1, 37, 20)
        await host.put(writer, event)
        self.assertEqual(await asyncio.wait_for(got.get(), 2), event)
        allowed = False
        revoke.set()
        self.assertEqual(await asyncio.wait_for(reader.read(), 2), b"")
        writer.close()
        reader, writer, status = await open_session(valid)
        self.assertEqual(int.from_bytes(status, "big"), 1)
        await asyncio.wait_for(reader.read(), 2)
        writer.close()


class LauncherIdentityTest(unittest.TestCase):
    def test_first_run_and_two_launchers_share_one_complete_identity(self):
        import concurrent.futures
        import hashlib
        import ssl

        spec = importlib.util.spec_from_file_location("fold_vnc_start", HOST / "start.py")
        launcher = importlib.util.module_from_spec(spec)
        import sys
        from unittest import mock

        with mock.patch.dict(sys.modules, {"host": host}):
            spec.loader.exec_module(launcher)
        with tempfile.TemporaryDirectory() as temporary:
            base = Path(temporary) / "identity-store"
            with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
                f1 = pool.submit(launcher.certificate, base)
                f2 = pool.submit(launcher.certificate, base)
                first, second = f1.result(), f2.result()
            self.assertEqual(first, second)
            cert, key, pin = first
            self.assertEqual(key.stat().st_mode & 0o077, 0)
            reference = (
                hashlib.sha256(ssl.PEM_cert_to_DER_cert(cert.read_text())).digest().hex(":").upper()
            )
            self.assertEqual(pin, reference)
            chain = Path(temporary) / "chain.pem"
            chain.write_bytes(cert.read_bytes() * 2)
            self.assertEqual(launcher.certificate_fingerprint(chain), reference)
            key.chmod(0o644)
            with self.assertRaises(ValueError):
                launcher.certificate(base)
