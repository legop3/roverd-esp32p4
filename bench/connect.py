"""Connect two native protocol harnesses to a development MRR server."""
import argparse
import asyncio
import json
from pathlib import Path

from websockets.asyncio.client import connect
from websockets.exceptions import ConnectionClosed


async def channel(host, name, management, port=65037):
    path = "/rover/management" if management else "/rover"
    async for ws in connect(f"ws://{host}:{port}{path}", proxy=None):
        process = await asyncio.create_subprocess_exec(
            Path(__file__).with_name("rover"), name,
            "management" if management else "control",
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
        )
        try:
            for _ in range(1 if management else 2):
                await ws.send((await process.stdout.readline()).decode().rstrip())
            async for wire in ws:
                if isinstance(wire, bytes):
                    continue
                try:
                    request = json.loads(wire)
                except ValueError:
                    continue
                process.stdin.write(json.dumps(request).encode() + b"\n")
                await process.stdin.drain()
                reply = (await process.stdout.readline()).decode().strip()
                if reply:
                    await ws.send(reply)
        except ConnectionClosed:
            pass
        finally:
            process.stdin.close()
            await process.wait()


async def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host")
    parser.add_argument("--name", default="p4-bench-sim")
    args = parser.parse_args()
    await asyncio.gather(*(channel(args.host, args.name, m) for m in (False, True)))


if __name__ == "__main__":
    asyncio.run(main())
