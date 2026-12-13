"""Run on the macOS DevEco build machine. Exercises the production RFB client with a loopback peer."""
from pathlib import Path
import argparse
import os
import select
import socket
import struct
import subprocess
import tempfile
import time
import zlib

TESTS = Path(__file__).resolve().parent
ROOT = TESTS.parents[1]
CPP = ROOT / "entry/src/main/cpp"


def receive(stream, size):
    result = bytearray()
    while len(result) < size:
        chunk = stream.recv(size - len(result))
        if not chunk:
            raise EOFError("Client closed early")
        result.extend(chunk)
    return bytes(result)


def authenticate(stream, width, height):
    assert receive(stream, 12) == b"RFB 003.003\n"
    stream.sendall(struct.pack("!I", 2) + bytes(range(16)))
    # Independent DES reference vector for the test password and fixed challenge.
    assert receive(stream, 16).hex() == "b6cdfeac10a6a456b5d53a1644a7a475"
    stream.sendall(bytes(4))
    assert receive(stream, 1) == b"\x01"
    pixel_format = struct.pack("!BBBBHHHBBB3x", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0)
    stream.sendall(struct.pack("!HH", width, height) + pixel_format + struct.pack("!I", 7) + b"fixture")


def verify_session(stream, check_pacing):
    authenticate(stream, 4, 3)
    depth, frame_sent = 32, False
    keys, mouse = [], []
    frame_ack = next_request = None
    while not (keys == [1, 0] and (1, 2, 1) in mouse and (0, 2, 1) in mouse
               and (not check_pacing or next_request is not None)):
        op = receive(stream, 1)[0]
        if op == 0:  # SetPixelFormat
            depth = receive(stream, 19)[3]
        elif op == 2:  # SetEncodings
            receive(stream, 1)
            receive(stream, 4 * int.from_bytes(receive(stream, 2), "big"))
        elif op == 3:  # FramebufferUpdateRequest
            receive(stream, 9)
            if not frame_sent:
                compressor = zlib.compressobj()
                tile = bytes([1]) + bytes([127]) * min(depth // 8, 3)
                chunk = compressor.compress(tile) + compressor.flush(zlib.Z_SYNC_FLUSH)
                if check_pacing:
                    rect = struct.pack("!HHHHiI", 0, 0, 4, 3, 16, len(chunk))
                    sent_at = time.monotonic()
                    stream.sendall(b"\0\0\0\1" + rect + chunk)
                else:
                    # Delay the first payload of a multi-rectangle update until the
                    # next capture request arrives. Waiting for the tail deadlocks.
                    # The header arrives before the 15 FPS deadline. The peer
                    # holds the payload until it sees the next paced request.
                    # An implementation which only schedules at end-of-decode
                    # leaves both sides waiting.
                    before_header = time.monotonic()
                    first = struct.pack("!HHHHiI", 0, 0, 4, 2, 16, len(chunk))
                    last = struct.pack("!HHHHi", 0, 2, 4, 1, 0) + bytes(4 * (depth // 8))
                    stream.sendall(b"\0\0\0\2" + first)
                    assert receive(stream, 10) == struct.pack("!BB4H", 3, 1, 0, 0, 4, 3)
                    elapsed = time.monotonic() - before_header
                    print(f"Split-payload capture request {elapsed * 1000:.1f} ms", flush=True)
                    assert 0.040 <= elapsed < 0.75, "next capture missed its independent deadline"
                    stream.sendall(chunk + last)
                frame_sent = True
            elif check_pacing and next_request is None:
                next_request = time.monotonic() - sent_at
        elif op == 4:
            down, key = struct.unpack("!B2xI", receive(stream, 7))
            if key == ord("a"):
                keys.append(down)
                if down and check_pacing:
                    frame_ack = time.monotonic() - sent_at
        elif op == 5:
            mouse.append(struct.unpack("!BHH", receive(stream, 5)))
        else:
            raise AssertionError(f"Unexpected client message {op}")
    assert frame_sent
    if check_pacing:
        print(f"ZRLE loopback frame callback {frame_ack * 1000:.1f} ms, "
              f"next request {next_request * 1000:.1f} ms", flush=True)
        assert frame_ack < next_request, "the next request held up an already received frame"
        # The 15 FPS fixture has a 67 ms interval. Allow local scheduling jitter
        # but catch accidentally eliminating request pacing together with the wait.
        assert next_request >= 0.045, "incremental updates exceeded the configured request rate"


def verify_input_repair(stream):
    authenticate(stream, 4, 3)
    assert receive(stream, 1) == bytes([0])
    pixel_bytes = receive(stream, 19)[3] // 8
    assert receive(stream, 2) == bytes([2, 0])
    receive(stream, 4 * int.from_bytes(receive(stream, 2), "big"))
    assert receive(stream, 10) == struct.pack("!BB4H", 3, 0, 0, 0, 4, 3)
    header = bytes((0, 0, 0, 1)) + struct.pack("!HHHHi", 0, 0, 4, 3, 0)
    stream.sendall(header + bytes(12 * pixel_bytes))
    assert receive(stream, 10) == struct.pack("!BB4H", 3, 1, 0, 0, 4, 3)
    # Nothing changed, and we did not submit input yet.
    assert not select.select([stream], [], [], 2.1)[0]
    for mask in (1, 0):
        assert receive(stream, 6) == struct.pack("!BBHH", 5, mask, 2, 1)
    stream.settimeout(3.5)
    assert receive(stream, 10) == struct.pack("!BB4H", 3, 0, 0, 0, 4, 3)
    stream.sendall(header + bytes([255]) * (12 * pixel_bytes))


def verify_capture_under_load(stream):
    authenticate(stream, 512, 128)
    assert receive(stream, 1) == bytes([0])
    pixel_bytes = receive(stream, 19)[3] // 8
    assert receive(stream, 2) == bytes([2, 0])
    receive(stream, 4 * int.from_bytes(receive(stream, 2), "big"))

    def request(incremental):
        assert receive(stream, 10) == struct.pack("!BB4H", 3, incremental, 0, 0, 512, 128)

    request(0)
    observed = []
    for frame in range(6):
        # Three slow deliveries, two small edits, then a large update. A
        # delayed tail must never suspend the independent capture deadline.
        broad = frame not in (3, 4)
        w, h = (512, 128) if broad else (1, 1)
        header = bytes([0, 0, 0, 1]) + struct.pack("!HHHHi", 0, 0, w, h, 0)
        pixels = bytes(w * h * pixel_bytes)
        if broad:
            stream.sendall(header + pixels[:1024])
            start = time.monotonic()
            early = bool(select.select([stream], [], [], 0.055)[0])
            observed.append(early)
            # Independent tail delivery: even a client that never prefetches
            # receives the whole rectangle on the same timetable.
            time.sleep(max(0, start + 0.065 - time.monotonic()))
            stream.sendall(pixels[1024:])
        else:
            stream.sendall(header + pixels)
        if frame != 5:
            request(1)
    assert observed == [True] * 4, observed
    print("Capture before each delayed Raw payload tail:", observed, flush=True)


def verify_monitor_after_unlock(stream):
    authenticate(stream, 8960, 2270)
    assert receive(stream, 1) == b"\x00"
    pixel_bytes = receive(stream, 19)[3] // 8
    assert receive(stream, 1) == b"\x02"
    receive(stream, 1)
    def encodings():
        count = int.from_bytes(receive(stream, 2), "big")
        return struct.unpack(f"!{count}i", receive(stream, 4 * count))
    assert 1 in encodings()

    def request():
        assert receive(stream, 1) == b"\x03"
        return struct.unpack("!BHHHH", receive(stream, 9))

    def rectangle(w, h, encoding, pixels=b"", x=0, y=0):
        stream.sendall(b"\0\0\0\1" + struct.pack("!HHHHi", x, y, w, h, encoding) + pixels)

    def report_layout(middle_width):
        screens = [(0, 0, 2560, 1440), (2560, 0, middle_width, 1600), (5120, 110, 3840, 2160)]
        payload = bytes([len(screens), 0, 0, 0]) + b"".join(
            struct.pack("!I4HI", i, *rect, 0) for i, rect in enumerate(screens))
        rectangle(8960, 2270, -308, payload)

    assert request() == (0, 0, 0, 1, 1)
    # Do not provide pixels or layout until the first wait times out.
    # The next request must still be a 1x1 probe, never a full desktop.
    assert request() == (1, 0, 0, 1, 1)
    rectangle(1, 1, 0, bytes(pixel_bytes))
    selected = (2560, 0, 2560, 1600)
    assert request() == (0, *selected)
    # Selecting from the callback already requested a complete screen.
    # Sending a second request here can leave every click behind old captures.
    import select
    assert not select.select([stream], [], [], 0.05)[0], "duplicate capture while full refresh pending"
    # One known pixel can be moved on the selected screen. A source from
    # the unselected screen must trigger a full RAW/ZRLE repair and downgrade.
    rectangle(1, 1, 0, b"\xff" * pixel_bytes, x=2560)
    assert request() == (1, *selected)
    rectangle(1, 1, 1, struct.pack("!HH", 2560, 0), x=2561)
    assert request() == (1, *selected)
    rectangle(1, 1, 1, struct.pack("!HH", 0, 0), x=2562)
    assert receive(stream, 2) == b"\x02\x00" and 1 not in encodings()
    assert request() == (0, *selected)
    # A reply already queued before SetEncodings can still contain a stale copy.
    rectangle(1, 1, 1, struct.pack("!HH", 0, 0), x=2562)
    assert request() == (0, *selected)
    compressor = zlib.compressobj()
    white_tile = bytes([1]) + b"\xff" * min(3, pixel_bytes)
    chunk = compressor.compress(white_tile * (40 * 25)) + compressor.flush(zlib.Z_SYNC_FLUSH)
    rectangle(2560, 1600, 16, struct.pack("!I", len(chunk)) + chunk, x=2560)
    assert request() == (1, *selected)
    report_layout(2560)
    assert request() == (1, *selected)
    # macOS reports DesktopSize again when switching to the console user.
    rectangle(8960, 2270, -223)
    actual = request()
    assert actual == (0, *selected), f"Lost selected monitor after unlock: {actual}"
    rectangle(1, 1, 0, bytes(pixel_bytes), x=selected[0])
    assert request() == (1, *selected)
    # Rearranging monitors can invalidate a selected screen without changing the canvas size.
    report_layout(2000)
    assert request() == (0, 0, 0, 1, 1)
    # A real size change still discards the old region and requests fresh pixels.
    rectangle(1600, 900, -223)
    assert request() == (0, 0, 0, 1, 1)


def run(binary, mode):
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(8)
        client = subprocess.Popen([binary, str(listener.getsockname()[1]), mode])
        try:
            if mode != "broker":
                # Route withdrawn or wrong source interface after TCP connect.
                # Neither socket may exchange RFB data.
                for _ in range(2):
                    stream, _ = listener.accept()
                    with stream:
                        stream.settimeout(3)
                        assert stream.recv(1) == b""
                shared, _ = listener.accept()
                with shared:
                    shared.sendall(b"P")
            for attempt in range(6 if mode != "broker" else 7):
                stream, _ = listener.accept()
                with stream:
                    stream.settimeout(6)
                    if mode == "broker":
                        assert receive(stream, 32) == b"\x11" * 32
                        stream.sendall(b"\x22" * 32)
                    stream.sendall(b"HTTP/1.1 200" if attempt == 1 else b"RFB 003.889\n")
                    if attempt == 6:
                        verify_monitor_after_unlock(stream)
                    elif attempt == 5:
                        verify_input_repair(stream)
                    elif attempt == 4:
                        verify_capture_under_load(stream)
                    elif attempt >= 2:
                        verify_session(stream, check_pacing=attempt == 2)
            assert client.wait(8) == 0
        finally:
            if client.poll() is None:
                client.kill()
                client.wait()


def copy_prefix_timing(binary, require_overlap):
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        client = subprocess.Popen([binary, str(listener.getsockname()[1]), "copy-prefix"])
        try:
            stream, _ = listener.accept()
            with stream:
                stream.settimeout(3)
                stream.sendall(b"RFB 003.889\n")
                authenticate(stream, 4, 3)
                assert receive(stream, 1) == bytes([0])
                channels = receive(stream, 19)[3] // 8
                assert receive(stream, 2) == bytes([2, 0])
                receive(stream, 4 * int.from_bytes(receive(stream, 2), "big"))
                def request(incremental):
                    assert receive(stream, 10) == struct.pack("!BB4H", 3, incremental, 0, 0, 4, 3)
                raw = lambda y,w,h: struct.pack("!4Hi", 0, y, w, h, 0)
                request(0)
                stream.sendall(bytes([0,0,0,1]) + raw(0,4,3) + b"\xff"*(4*channels) + bytes(8*channels))
                request(1)
                started = time.monotonic()
                stream.sendall(bytes([0,0,0,2]) + struct.pack("!4Hi2H",0,1,4,1,1,0,0))
                early = bool(select.select([stream], [], [], .230)[0])
                if early:
                    request(1)
                    elapsed = time.monotonic()-started
                time.sleep(max(0, .250 - (time.monotonic()-started)))
                stream.sendall(raw(2,4,1) + b"\xff"*(4*channels))
                if not early:
                    request(1)
                    elapsed = time.monotonic()-started
                stream.sendall(bytes([0,0,0,1]) + raw(0,1,1) + bytes(channels))
                assert client.wait(4) == 0, "copied or trailing pixels corrupted"
                print(f"CopyRect prefix: next request after {elapsed*1000:.1f} ms; before tail: {early}", flush=True)
                if require_overlap:
                    assert early, "capture waited for the trailing rectangle"
        finally:
            if client.poll() is None:
                client.kill()
                client.wait()


def verify_priority_capture(binary):
    with socket.create_server(("127.0.0.1", 0)) as listener:
        listener.settimeout(5)
        with subprocess.Popen([str(binary), str(listener.getsockname()[1]), "pointer-priority"]) as client:
            stream, _ = listener.accept()
            with stream:
                stream.settimeout(3)
                stream.sendall(b"RFB 003.889\n")
                authenticate(stream, 1024, 512)
                assert receive(stream, 1) == b"\0"
                pixel_bytes = receive(stream, 19)[3] // 8
                assert receive(stream, 2) == bytes([2, 0])
                receive(stream, 4 * int.from_bytes(receive(stream, 2), "big"))
                full = (0, 0, 1024, 512)
                def req(incr):
                    return struct.pack("!BB4H", 3, incr, *full)
                pixels = bytes([180]) * (1024 * 512 * pixel_bytes)
                frame = bytes([0, 0, 0, 1]) + struct.pack("!4Hi", *full, 0) + pixels
                assert receive(stream, 10) == req(0)
                stream.sendall(frame)
                assert receive(stream, 10) == req(1)
                time.sleep(.07)
                stream.sendall(frame)
                # Leave the ordinary incremental outstanding. At the screen's
                # lower right a burst of three clicks must add only one bounded
                # area. It follows DOWN immediately, before the corresponding UP.
                buttons, requests = [], []
                while len(buttons) < 6:
                    opcode = receive(stream, 1)[0]
                    if opcode == 3:
                        body = struct.unpack("!B4H", receive(stream, 9))
                        if not body[0]: assert buttons == [1]
                        requests.append(body)
                    else:
                        assert opcode == 5
                        mask, x, y = struct.unpack("!BHH", receive(stream, 5))
                        assert (x, y) == (1012, 503)
                        buttons.append(mask)
                assert buttons == [1, 0] * 3
                assert requests == [(1, *full), (0, 640, 384, 384, 128)], requests
                # One coalesced response satisfies both requests. The reader
                # must resume ordinary whole-selected-screen damage tracking.
                stream.sendall(frame)
                assert receive(stream, 10) == req(1)
                assert client.wait(timeout=3) == 0
                print("Click burst: one clipped refresh, ordered edges, whole-screen updates resumed.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--compare-copy-reference", type=Path,
                        help="optional earlier engine source, for a scheduling-only reference run")
    options = parser.parse_args()
    sdk = Path(os.environ.get("DEVECO_ROOT", "/Applications/DevEco-Studio.app/Contents"))
    ssl = sdk / "tools/emulator"
    sources = ["common/" + name + ".cpp" for name in
               ("fold_mesh_dial", "system_vpn_dial", "network_generation_fence", "happy_eyeballs_connector", "safe_log", "endpoint_address_policy")]
    sources.extend("vnc/" + name + ".cpp" for name in
                   ("vnc_transport", "vnc_certificate_probe", "vnc_des", "vnc_cursor_protocol", "vnc_rfb_protocol", "vnc_rfb_engine"))
    if options.compare_copy_reference:
        sources[sources.index("vnc/vnc_rfb_engine.cpp")] = str(options.compare_copy_reference.resolve())
    with tempfile.NamedTemporaryFile(prefix="vnc-session-", delete=False) as temp:
        binary = Path(temp.name)
    try:
        subprocess.run(["clang++", "-std=c++17", "-DRDP_TESTS_ONLY", "-DFOLD_VPN_PLATFORM_FIXTURE", "-pthread", "-I.", "-Ivnc",
                        "-idirafter", str(sdk / "sdk/default/openharmony/native/sysroot/usr/include"),
                        "-Wno-ignored-availability-without-sdk-settings", "-Wno-availability",
                        "-I" + str(ROOT / "libs/openssl/install/arm64-v8a/include"), "-Wl,-rpath," + str(ssl),
                        TESTS / "vnc_mesh_session_client.cpp", TESTS / "vnc_vpn_platform_fixture.cpp", *sources, ssl / "libssl.3.dylib",
                        ssl / "libcrypto.3.dylib", "-lz", "-o", binary], cwd=CPP, check=True)
        for _ in range(3):
            copy_prefix_timing(binary, not options.compare_copy_reference)
        if options.compare_copy_reference:
            raise SystemExit(0)
        verify_priority_capture(binary)
        run(binary, "broker")
        run(binary, "vpn")
        run(binary, "legacy")
        print("Passed BackToPC and system VPN fixtures, route withdrawal and denial, VNC service detection, authentication, reconnect, input, selected-screen refresh after unlock and resize.")
    finally:
        binary.unlink(missing_ok=True)
