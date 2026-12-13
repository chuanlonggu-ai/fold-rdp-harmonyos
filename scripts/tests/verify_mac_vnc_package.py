"""Compare every framebuffer pixel through an actual packaged Mac VNC host over pinned TLS."""

from argparse import ArgumentParser
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import hashlib
import socket
import ssl
import struct
import subprocess
import zlib

from PIL import Image, ImageFont
from test_vnc_scroll_fixture import draw_update, replay
from vnc_scroll_fixture import FULL, RGB565, RGB888, read_exact, run_session, scroll_tiles

CHALLENGE = bytes(range(16))
# Independent known-answer test vector for the local mock only.
RESPONSE = bytes.fromhex("b6cdfeac10a6a456b5d53a1644a7a475")


def authenticate(stream):
    stream.sendall(bytes([1, 2]))
    assert read_exact(stream, 1) == bytes([2])
    stream.sendall(CHALLENGE)
    if read_exact(stream, 16) != RESPONSE:
        stream.sendall(struct.pack("!II", 1, 0))
        raise ValueError("test password rejected")
    stream.sendall(bytes(4))


def capture(context, port, fmt, copy):
    frame = Image.new("LA" if fmt == RGB565 else "RGB", FULL[2:])
    inflater = zlib.decompressobj()
    digests = []
    with socket.create_connection(("127.0.0.1", port), timeout=5) as tcp, context.wrap_socket(
        tcp, server_hostname="localhost"
    ) as wire:
        assert wire.selected_alpn_protocol() == "fold-rfb/1"
        wire.sendall(read_exact(wire, 12))
        assert read_exact(wire, 2) == bytes([1, 2])
        wire.sendall(bytes([2]))
        assert read_exact(wire, 16) == CHALLENGE
        wire.sendall(RESPONSE)
        assert read_exact(wire, 4) == bytes(4)
        wire.sendall(bytes([1]))
        header = read_exact(wire, 24)
        read_exact(wire, int.from_bytes(header[-4:], "big"))
        wire.sendall(bytes(4) + fmt)
        enc = [16, 1, 0] if copy else [16, 0]
        wire.sendall(struct.pack("!BBH", 2, 0, len(enc)) + struct.pack(f"!{len(enc)}i", *enc))
        for i in range(9):
            if i == 3:
                wire.sendall(struct.pack("!BBHH", 5, 1, 100, 120))
            wire.sendall(struct.pack("!BB4H", 3, int(i > 0), *FULL))
            draw_update(wire, frame, inflater, fmt)
            digests.append(hashlib.sha256(frame.tobytes()).digest())
    return digests


def main():
    p = ArgumentParser(description=__doc__)
    p.add_argument("--host", type=Path, required=True)
    p.add_argument("--cert", type=Path, required=True)
    p.add_argument("--key", type=Path, required=True)
    options = p.parse_args()
    ctx = ssl.create_default_context(cafile=str(options.cert))
    ctx.set_alpn_protocols(["fold-rfb/1"])
    tiles = scroll_tiles(ImageFont.load_default())
    results = []
    with socket.create_server(("127.0.0.1", 0)) as local, ThreadPoolExecutor(
        max_workers=1
    ) as thread:
        local.settimeout(10)
        with socket.create_server(("127.0.0.1", 0)) as reserved:
            port = reserved.getsockname()[1]

        def serve():
            peer, _ = local.accept()
            with peer:
                try:
                    run_session(
                        peer,
                        tiles,
                        0,
                        offer_scroll_copy=True,
                        show_counter=True,
                        authenticate=authenticate,
                    )
                except EOFError:
                    pass

        proc = subprocess.Popen(
            [
                str(options.host),
                "--bind",
                "127.0.0.1",
                "--port",
                str(port),
                "--mac-port",
                str(local.getsockname()[1]),
                "--cert",
                str(options.cert),
                "--key",
                str(options.key),
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        try:
            startup = []
            for line in proc.stdout:
                startup.append(line.rstrip())
                if line.startswith("Listening"):
                    break
            else:
                raise RuntimeError("packaged host did not start: " + " ".join(startup[-3:]))
            for fmt in (RGB565, RGB888):
                for copy in (False, True):
                    reference, _ = replay(
                        lambda peer: run_session(
                            peer, tiles, 0, offer_scroll_copy=True, show_counter=True
                        ),
                        fmt,
                        copy,
                    )
                    future = thread.submit(serve)
                    received = capture(ctx, port, fmt, copy)
                    future.result(timeout=3)
                    assert received == reference, (fmt[0], copy)
                    results.append((fmt[0], copy, len(received)))
        finally:
            proc.terminate()
            proc.wait(timeout=5)
    print("Matched complete frame hashes (bits, copy, frames):", results)


if __name__ == "__main__":
    main()
