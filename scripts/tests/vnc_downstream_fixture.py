"""Pause only the download side of a loopback QA TCP stream for ten seconds on SIGUSR1."""
import argparse
import asyncio
import os
import signal
import socket
import time


async def serve(port, relay_port):
    loop = asyncio.get_running_loop()
    readable = asyncio.Event()
    readable.set()
    sessions = set()

    def resume():
        readable.set()
        print(f"resumed {time.monotonic():.6f} wall={time.time():.6f}", flush=True)

    def pause():
        if len(sessions) != 1 or not readable.is_set():
            print(f"refused active={len(sessions)}", flush=True)
            return
        readable.clear()
        print(f"paused {time.monotonic():.6f} wall={time.time():.6f} active=1", flush=True)
        loop.call_later(10, resume)

    async def copy(reader, writer, download):
        while True:
            if download:
                await readable.wait()
            data = await reader.read(32*1024)
            if not data:
                writer.write_eof()
                return
            if download:
                await readable.wait()
            writer.write(data)
            await writer.drain()

    async def accept(reader, client):
        remote = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        remote.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 16*1024)
        remote.setblocking(False)
        server = None
        tasks = []
        try:
            await loop.sock_connect(remote, ("127.0.0.1", relay_port))
            server_reader, server = await asyncio.open_connection(sock=remote, limit=16*1024)
            sessions.add(client)
            tasks = [asyncio.create_task(copy(reader, server, False)),
                     asyncio.create_task(copy(server_reader, client, True))]
            await asyncio.gather(*tasks)
        except (OSError, ConnectionError):
            pass
        finally:
            for task in tasks:
                task.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)
            sessions.discard(client)
            client.close()
            if server: server.close()
            else: remote.close()

    loop.add_signal_handler(signal.SIGUSR1, pause)
    async with await asyncio.start_server(accept, "127.0.0.1", port, limit=16*1024) as server:
        print(f"loopback downstream fixture pid={os.getpid()}", flush=True)
        await server.serve_forever()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--relay-port", type=int, required=True)
    args = parser.parse_args()
    if args.port == args.relay_port: parser.error("ports must differ")
    asyncio.run(serve(args.port, args.relay_port))
