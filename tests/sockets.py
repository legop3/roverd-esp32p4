"""Exercise the native rover against a local WebSocket peer."""
import asyncio
import json
from pathlib import Path
import sys

from websockets.asyncio.server import serve

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "bench"))
from connect import channel


async def main():
    completed = asyncio.Queue()

    async def peer(ws):
        path = ws.request.path
        hello = json.loads(await ws.recv())
        assert hello["type"] == "hello" and hello["name"] == "p4-test"
        if path == "/rover":
            assert json.loads(await ws.recv())["type"] == "roverState"
            assert hello["peripherals"][0]["controls"][0]["id"] == "output"
        else:
            assert path == "/rover/management" and hello["schema"]["readOnly"]
        await ws.send(json.dumps({
            "type": "peripheral", "id": "gpio-test",
            "peripheral": {"id": "gpio", "control": "output", "value": True},
        }))
        reply = json.loads(await ws.recv())
        assert reply["type"] == "ack" and reply["id"] == "gpio-test"
        assert reply["status"] == ("ok" if path == "/rover" else "error")
        await completed.put(path)

    async with serve(peer, "127.0.0.1", 0) as server:
        port = server.sockets[0].getsockname()[1]
        tasks = [asyncio.create_task(channel("127.0.0.1", "p4-test", m, port))
                 for m in (True, False)]
        try:
            counts = {"/rover": 0, "/rover/management": 0}
            async with asyncio.timeout(15):
                while min(counts.values()) < 2:
                    counts[await completed.get()] += 1
        finally:
            for task in tasks:
                task.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)


if __name__ == "__main__":
    asyncio.run(main())
