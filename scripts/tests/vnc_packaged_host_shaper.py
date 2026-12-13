"""Loopback lab link. Stage complete FBUs from a real TLS Mac host, then charge 32 ms and 18 Mbit/s."""

import argparse
import asyncio
import struct
import ssl
from vnc_mac_host_pacing import PacedSession, host


class PassPixels:
    def encode(self, kind, payload, width, height, fmt):
        if kind == host.ZRLE:
            return kind, struct.pack("!I", len(payload)) + payload
        return kind, payload


class WireSession(PacedSession):
    def request(self, message):
        return True


async def main(port, host_port, cert, key):
    inbound = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    inbound.minimum_version = ssl.TLSVersion.TLSv1_2
    inbound.load_cert_chain(cert, key)
    inbound.set_alpn_protocols(["fold-rfb/1"])
    outbound = ssl.create_default_context(cafile=cert)
    outbound.set_alpn_protocols(["fold-rfb/1"])

    async def serve(client, viewer):
        remote = None
        tasks = []
        try:
            reader, remote = await asyncio.open_connection(
                "127.0.0.1", host_port, ssl=outbound, server_hostname="localhost"
            )
            assert remote.get_extra_info("ssl_object").selected_alpn_protocol() == "fold-rfb/1"
            fmt = await asyncio.wait_for(
                host.authenticate(client, viewer, reader, remote, False), 30
            )
            selected = viewer.get_extra_info("ssl_object").selected_alpn_protocol()
            if selected != "fold-rfb/1":
                raise ValueError("viewer did not negotiate capture relay mode")
            print("Signed viewer negotiated fold-rfb/1 after password authentication", flush=True)
            session = WireSession(fmt, None)
            session.encoder = PassPixels()
            tasks = [
                asyncio.create_task(session.inputs(client, remote)),
                asyncio.create_task(session.updates(reader, viewer, remote)),
            ]
            done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
            for t in done:
                t.result()
        except (OSError, EOFError, ValueError, asyncio.TimeoutError):
            pass
        finally:
            for t in tasks:
                t.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)
            if remote:
                remote.close()
            viewer.close()

    listener = await asyncio.start_server(
        serve, "127.0.0.1", port, ssl=inbound, ssl_handshake_timeout=8
    )
    async with listener:
        await listener.serve_forever()


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("port", type=int)
    p.add_argument("host_port", type=int)
    p.add_argument("cert")
    p.add_argument("key")
    asyncio.run(main(**vars(p.parse_args())))
