"""Compare every reconstructed screen pixel for copy-assisted and ZRLE-only scrolling."""
import hashlib
import socket
import struct
import unittest
import zlib
from concurrent.futures import ThreadPoolExecutor
from types import SimpleNamespace

from PIL import Image, ImageFont
from vnc_scroll_fixture import FULL, HEIGHT, RGB565, RGB888, WIDTH, read_exact, run_session, scroll_tiles
from vnc_sparse_fixture import serve as serve_sparse


def draw_update(wire, frame, inflater, pixel_format):
    _, _, count = struct.unpack("!BBH", read_exact(wire, 4))
    copies = 0
    for _ in range(count):
        x, y, w, h, encoding = struct.unpack("!4Hi", read_exact(wire, 12))
        if encoding == -308:
            screens = read_exact(wire, 4)[0]
            read_exact(wire, 16 * screens)
        elif encoding == 1:
            sx, sy = struct.unpack("!2H", read_exact(wire, 4))
            frame.paste(frame.crop((sx, sy, sx + w, sy + h)), (x, y))
            copies += 1
        elif encoding == 0:
            wire_width = pixel_format[0] // 8
            data = read_exact(wire, w * h * wire_width)
            if wire_width == 4:
                # Fixture Raw pixels use B,G,R,X. Its ZRLE encodes B,G,R.
                tile = Image.frombytes("RGBA", (w, h), data).convert("RGB")
            else:
                tile = Image.frombytes(frame.mode, (w, h), data)
            frame.paste(tile, (x, y))
        elif encoding == 16:
            size = int.from_bytes(read_exact(wire, 4), "big")
            pixels = inflater.decompress(read_exact(wire, size))
            pos = 0
            for row in range(0, h, 64):
                for col in range(0, w, 64):
                    kind = pixels[pos]
                    pos += 1
                    tile_size = min(64, w - col), min(64, h - row)
                    channels = len(frame.getbands())
                    if kind == 1:
                        end = pos + channels
                        tile = Image.new(frame.mode, tile_size, tuple(pixels[pos:end]))
                    elif kind == 128:
                        output = bytearray()
                        end = pos
                        length = tile_size[0] * tile_size[1] * channels
                        while len(output) < length:
                            color = pixels[end:end + channels]
                            end += channels
                            run = 1
                            while pixels[end] == 255:
                                run += 255
                                end += 1
                            run += pixels[end]
                            end += 1
                            assert len(output) + run * channels <= length
                            output.extend(color * run)
                        tile = Image.frombytes(frame.mode, tile_size, bytes(output))
                    else:
                        assert kind == 0, f"Unexpected fixture tile {kind}"
                        end = pos + tile_size[0] * tile_size[1] * channels
                        tile = Image.frombytes(frame.mode, tile_size, pixels[pos:end])
                    frame.paste(tile, (x + col, y + row))
                    pos = end
            assert pos == len(pixels)
        else:
            raise AssertionError(f"Unexpected fixture encoding {encoding}")
    return copies


def replay(serve_session, pixel_format, copy, check_screen=None, frames=9, requests=None):
    client, peer = socket.socketpair()

    def serve():
        with peer:
            try:
                serve_session(peer)
            except EOFError:
                pass

    frame = Image.new("LA" if pixel_format == RGB565 else "RGB", (WIDTH, HEIGHT))
    inflater = zlib.decompressobj()
    hashes, copies = [], []
    with ThreadPoolExecutor(max_workers=1) as executor:
        server = executor.submit(serve)
        with client:
            client.settimeout(15)
            client.sendall(read_exact(client, 12))
            assert read_exact(client, 2) == bytes([1, 1])
            client.sendall(bytes([1]))
            assert read_exact(client, 4) == bytes(4)
            client.sendall(bytes([1]))
            init = read_exact(client, 24)
            read_exact(client, int.from_bytes(init[-4:], "big"))
            client.sendall(bytes(4) + pixel_format)
            encodings = [16, 1, 0] if copy else [16, 0]
            client.sendall(struct.pack("!BBH", 2, 0, len(encodings)) +
                           struct.pack(f"!{len(encodings)}i", *encodings))
            for i in range(frames):
                if i == 3:
                    client.sendall(struct.pack("!BBHH", 5, 1, 100, 120))
                incremental, bounds = requests[i] if requests else (int(i > 0), FULL)
                client.sendall(struct.pack("!BB4H", 3, incremental, *bounds))
                copies.append(draw_update(client, frame, inflater, pixel_format))
                if check_screen:
                    check_screen(i, frame)
                hashes.append(hashlib.sha256(frame.tobytes()).digest())
        server.result(timeout=5)
    return hashes, sum(copies)


class ScrollFixtureTest(unittest.TestCase):
    def test_identical_pixels_after_up_down_scroll_and_click(self):
        for fmt in (RGB565, RGB888):
            with self.subTest(bits=fmt[0]):
                tiles = scroll_tiles(ImageFont.load_default())
                def serve(peer):
                    run_session(peer, tiles, 0, offer_scroll_copy=True)
                reference, plain_copies = replay(serve, fmt, False)
                moved, negotiated_copies = replay(serve, fmt, True)
                self.assertEqual(plain_copies, 0)
                self.assertEqual(negotiated_copies, 7)
                self.assertGreater(len(set(reference)), 6)
                self.assertEqual(moved, reference)

    def test_partial_refresh_preserves_damage_outside_the_clicked_area(self):
        for fmt in (RGB565, RGB888):
            for copy in (False, True):
                with self.subTest(bits=fmt[0], copy=copy):
                    tiles = scroll_tiles(ImageFont.load_default())
                    def serve(peer):
                        run_session(peer, tiles, 0, offer_scroll_copy=copy, show_counter=True)
                    snapshots = []
                    # Straddle both the scrolling area and half of the marker.
                    # Step 3 clicks before requesting that area; step 4 must
                    # also deliver the other half and resume the full animation.
                    requests = [(0, FULL), (1, FULL), (1, FULL),
                                (0, (1480, 940, 84, 260)), (1, FULL)]
                    replay(serve, fmt, copy, lambda i, img: snapshots.append(img.copy()),
                           frames=len(requests), requests=requests)
                    before, partial, restored = snapshots[2:]
                    self.assertNotEqual(partial.getpixel((1532, 1060)), before.getpixel((1532, 1060)))
                    self.assertEqual(partial.getpixel((1600, 1060)), before.getpixel((1600, 1060)))
                    self.assertEqual(restored.getpixel((1600, 1060)), partial.getpixel((1532, 1060)))
                    self.assertEqual(before.crop((1480, 940, 1564, 1040)).tobytes(),
                                     partial.crop((1480, 940, 1564, 1040)).tobytes())
                    self.assertNotEqual(before.crop((0, 0, 2560, 960)).tobytes(),
                                        restored.crop((0, 0, 2560, 960)).tobytes())

    def test_broad_redraw_matches_sparse_updates_pixel_for_pixel(self):
        def frames(mode):
            options = SimpleNamespace(mode=mode, interval_ms=0, silent_after=None, quiet_after=None)
            return replay(lambda peer: serve_sparse(peer, options), RGB888, False)[0]
        sparse = frames("sparse")
        self.assertNotEqual(sparse[1], sparse[2])
        self.assertEqual(sparse, frames("broad"))

    def test_pointer_counter_changes_only_after_input(self):
        options = SimpleNamespace(mode="pointer", interval_ms=0, silent_after=None, quiet_after=None)
        def check(update, frame):
            bits = [frame.getpixel((1508 + 16*i, 1168)) for i in range(8)]
            self.assertEqual(bits[0], (255, 255, 255) if update >= 3 else (0, 0, 0))
            self.assertEqual(bits[1:], [(0, 0, 0)] * 7)
        replay(lambda peer: serve_sparse(peer, options), RGB888, False, check)

    def test_visible_counter_encodes_the_frame_sequence(self):
        tiles = scroll_tiles(ImageFont.load_default())
        def check_screen(update, frame):
            bits = [frame.getpixel((1508 + 16*i, 1168)) for i in range(8)]
            self.assertTrue(all(value in ((0, 0, 0), (255, 255, 255)) for value in bits))
            actual = sum((value[0] != 0) << i for i, value in enumerate(bits))
            self.assertEqual(actual, max(0, update - 1))
        replay(lambda peer: run_session(peer, tiles, 0, show_counter=True), RGB888, False, check_screen)


if __name__ == "__main__":
    unittest.main()
