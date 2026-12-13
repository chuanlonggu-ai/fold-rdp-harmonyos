"""Forward a loopback-only QA RDP connection. Send SIGUSR1 to drop its TCP stream."""
import argparse
import asyncio
import os
import signal
import time


async def relay(reader, writer):
    while True:
        data = await reader.read(65536)
        if not data:
            return
        writer.write(data)
        await writer.drain()


async def serve(listen_port, target_port):
    active = set()

    def drop():
        print(f"drop {time.time():.6f} connections={len(active)}", flush=True)
        for client, server in tuple(active):
            client.transport.abort()
            server.transport.abort()

    async def connect(client_reader, client_writer):
        try:
            server_reader, server_writer = await asyncio.open_connection("127.0.0.1", target_port)
        except OSError:
            client_writer.close()
            return
        pair = (client_writer, server_writer)
        active.add(pair)
        tasks = [asyncio.create_task(relay(client_reader, server_writer)),
                 asyncio.create_task(relay(server_reader, client_writer))]
        try:
            await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
        finally:
            for task in tasks:
                task.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)
            active.discard(pair)
            for writer in pair:
                writer.close()

    async with await asyncio.start_server(connect, "127.0.0.1", listen_port) as listener:
        asyncio.get_running_loop().add_signal_handler(signal.SIGUSR1, drop)
        print(f"listening on 127.0.0.1:{listen_port}, pid={os.getpid()}", flush=True)
        await listener.serve_forever()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--listen-port", type=int, default=15390)
    parser.add_argument("--target-port", type=int, default=15389)
    args = parser.parse_args()
    if args.listen_port == args.target_port:
        parser.error("listen and target ports must differ")
    asyncio.run(serve(args.listen_port, args.target_port))
