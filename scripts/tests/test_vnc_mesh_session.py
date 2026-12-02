"""Run on the macOS DevEco build machine. Exercises the production RFB client with a loopback peer."""
from pathlib import Path
import os
import socket
import struct
import subprocess
import tempfile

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


def verify_session(stream):
    assert receive(stream, 12) == b"RFB 003.003\n"
    stream.sendall(struct.pack("!I", 2) + bytes(range(16)))
    # Independent DES reference vector for the test password and fixed challenge.
    assert receive(stream, 16).hex() == "b6cdfeac10a6a456b5d53a1644a7a475"
    stream.sendall(bytes(4))
    assert receive(stream, 1) == b"\x01"
    pixel_format = struct.pack("!BBBBHHHBBB3x", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0)
    stream.sendall(struct.pack("!HH", 4, 3) + pixel_format + struct.pack("!I", 7) + b"fixture")
    depth, frame_sent = 32, False
    keys, mouse = [], []
    while not (keys == [1, 0] and (1, 2, 1) in mouse and (0, 2, 1) in mouse):
        op = receive(stream, 1)[0]
        if op == 0:  # SetPixelFormat
            depth = receive(stream, 19)[3]
        elif op == 2:  # SetEncodings
            receive(stream, 1)
            receive(stream, 4 * int.from_bytes(receive(stream, 2), "big"))
        elif op == 3:  # FramebufferUpdateRequest
            receive(stream, 9)
            if not frame_sent:
                rect = struct.pack("!HHHHi", 0, 0, 4, 3, 0)
                stream.sendall(b"\0\0\0\1" + rect + bytes([127]) * (12 * (depth // 8)))
                frame_sent = True
        elif op == 4:
            down, key = struct.unpack("!B2xI", receive(stream, 7))
            if key == ord("a"):
                keys.append(down)
        elif op == 5:
            mouse.append(struct.unpack("!BHH", receive(stream, 5)))
        else:
            raise AssertionError(f"Unexpected client message {op}")
    assert frame_sent


def run(binary):
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(8)
        client = subprocess.Popen([binary, str(listener.getsockname()[1])])
        try:
            for attempt in range(4):
                stream, _ = listener.accept()
                with stream:
                    stream.settimeout(6)
                    assert receive(stream, 32) == b"\x11" * 32
                    stream.sendall(b"\x22" * 32)
                    stream.sendall(b"HTTP/1.1 200" if attempt == 1 else b"RFB 003.889\n")
                    if attempt >= 2:
                        verify_session(stream)
            assert client.wait(8) == 0
        finally:
            if client.poll() is None:
                client.kill()
                client.wait()


if __name__ == "__main__":
    sdk = Path(os.environ.get("DEVECO_ROOT", "/Applications/DevEco-Studio.app/Contents"))
    ssl = sdk / "tools/emulator"
    sources = ["common/" + name + ".cpp" for name in
               ("fold_mesh_dial", "network_generation_fence", "happy_eyeballs_connector", "safe_log", "endpoint_address_policy")]
    sources.extend("vnc/" + name + ".cpp" for name in
                   ("vnc_transport", "vnc_certificate_probe", "vnc_des", "vnc_cursor_protocol", "vnc_rfb_protocol", "vnc_rfb_engine"))
    with tempfile.NamedTemporaryFile(prefix="vnc-session-", delete=False) as temp:
        binary = Path(temp.name)
    try:
        subprocess.run(["clang++", "-std=c++17", "-DRDP_TESTS_ONLY", "-pthread", "-I.",
                        "-I" + str(ROOT / "libs/openssl/install/arm64-v8a/include"), "-Wl,-rpath," + str(ssl),
                        TESTS / "vnc_mesh_session_client.cpp", *sources, ssl / "libssl.3.dylib",
                        ssl / "libcrypto.3.dylib", "-lz", "-o", binary], cwd=CPP, check=True)
        run(binary)
        print("Passed VNC service detection, password authentication, two first frames and keyboard/mouse input.")
    finally:
        binary.unlink(missing_ok=True)
