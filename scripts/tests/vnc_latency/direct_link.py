"""Shape the downstream TCP stream of a loopback-only ordinary VNC fixture."""

import argparse
import asyncio


async def forward(client, viewer, server_port, delay_ms, mbps):
    writers = [viewer]
    tasks = []
    try:
        remote, server = await asyncio.open_connection("127.0.0.1", server_port)
        writers.append(server)
        loop = asyncio.get_running_loop()
        queue = asyncio.Queue(maxsize=8)

        async def inputs():
            while data := await client.read(16384):
                server.write(data)
                await server.drain()

        async def enqueue():
            due = loop.time()
            while data := await remote.read(16384):
                due = max(due, loop.time() + delay_ms / 1000)
                if mbps:
                    due += len(data) * 8 / (mbps * 1_000_000)
                await queue.put((due, data))
            await queue.put((0, b""))

        async def outputs():
            while True:
                due, data = await queue.get()
                if not data:
                    return
                await asyncio.sleep(max(0, due - loop.time()))
                viewer.write(data)
                await viewer.drain()

        tasks = [asyncio.create_task(f()) for f in (inputs, outputs, enqueue)]
        # A clean server EOF drains the remainder of the shaped stream first.
        done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
        for task in done:
            task.result()
        if done == {tasks[2]}:
            await asyncio.wait(tasks[:2], return_when=asyncio.FIRST_COMPLETED)
    finally:
        for task in tasks:
            task.cancel()
        await asyncio.gather(*tasks, return_exceptions=True)
        for writer in writers:
            writer.close()
        await asyncio.gather(*(w.wait_closed() for w in writers), return_exceptions=True)


async def main(args):
    async def connect(reader, writer):
        try:
            await forward(reader, writer, args.target_port, args.delay_ms, args.mbps)
        except OSError:
            pass  # A client may close its test session at any point.

    async with await asyncio.start_server(connect, "127.0.0.1", args.listen_port) as server:
        await server.serve_forever()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--listen-port", type=int, required=True)
    parser.add_argument("--target-port", type=int, required=True)
    parser.add_argument("--delay-ms", type=int, default=32)
    parser.add_argument("--mbps", type=int, default=18)
    args = parser.parse_args()
    if not (0 < args.listen_port <= 65535 and 0 < args.target_port <= 65535
            and args.listen_port != args.target_port):
        parser.error("two distinct local TCP ports are required")
    if not (0 <= args.delay_ms <= 10000 and 0 <= args.mbps <= 10000):
        parser.error("delay and bandwidth must be between 0 and 10000")
    asyncio.run(main(args))
