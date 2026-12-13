"""Test the real Mac host with the same per-update delay and bitrate as vnc_scroll_fixture."""

import asyncio
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "mac_vnc_host"))
import host


class PacedWriter:
    def __init__(self, writer):
        self.writer = writer
        self.frame = bytearray()
        self.frames = 0
        self.wire_bytes = 0

    def write(self, data):
        if len(self.frame) + len(data) > host.LIMIT:
            raise ValueError("test framebuffer message exceeds the fixture limit")
        self.frame.extend(data)

    async def drain(self):
        # Data are staged until all rectangles are available, like the baseline server.
        pass

    async def send_frame(self):
        frame, self.frame = self.frame, bytearray()
        self.frames += 1
        self.wire_bytes += len(frame)
        if self.frames % 90 == 0:
            print(f"PACED_FBU frames={self.frames} totalWireBytes={self.wire_bytes}", flush=True)
        await asyncio.sleep(0.032)
        start = asyncio.get_running_loop().time()
        for pos in range(0, len(frame), 16384):
            end = min(pos + 16384, len(frame))
            due = start + end * 8 / 18e6
            await asyncio.sleep(max(0, due - asyncio.get_running_loop().time()))
            self.writer.write(frame[pos:end])
            await self.writer.drain()


class PacedSession(host.Session):
    async def updates(self, source, target, mac):
        self.paced = PacedWriter(target)
        await super().updates(source, self.paced, mac)

    async def completed(self, mac):
        await self.paced.send_frame()
        await super().completed(mac)


if __name__ == "__main__":
    host.Session = PacedSession
    asyncio.run(host.run(host.arguments(), local_fixture=True))
