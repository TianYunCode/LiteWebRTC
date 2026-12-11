#!/usr/bin/env python3
"""Independent aiortc peer, test-only: pip install aiortc==1.14.0.

No Python packages are required by the library or its normal C integration test.
"""
import asyncio
import sys
from aiortc import RTCConfiguration, RTCPeerConnection, RTCSessionDescription


async def run(executable, native_offer):
    peer = RTCPeerConnection(RTCConfiguration(iceServers=[]))
    process = await asyncio.create_subprocess_exec(
        executable, "offer" if native_offer else "answer",
        stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.PIPE,
    )
    received = asyncio.Event()
    errors = []
    async def drain_stderr():
        chunks = []
        while True:
            line = await process.stderr.readline()
            if not line:
                break
            chunks.append(line)
        return b"".join(chunks).decode()
    stderr_task = asyncio.create_task(drain_stderr())
    payload = bytes((i * 37) % 256 for i in range(32768))

    async def read_sdp():
        lines = []
        while True:
            line = await process.stdout.readline()
            if not line:
                raise RuntimeError("native peer exited before publishing SDP")
            if line.strip() == b".":
                return b"".join(lines).decode()
            lines.append(line)

    def send_sdp(sdp):
        process.stdin.write(sdp.encode() + b".\n")

    if native_offer:
        @peer.on("datachannel")
        def channel_open(channel):
            @channel.on("message")
            def message(value):
                if value != "hello":
                    errors.append("wrong native greeting")
                channel.send("hello")
                received.set()

        offer = await asyncio.wait_for(read_sdp(), 5)
        await peer.setRemoteDescription(RTCSessionDescription(offer, "offer"))
        await peer.setLocalDescription(await peer.createAnswer())
        send_sdp(peer.localDescription.sdp)
    else:
        channel = peer.createDataChannel("echo")

        @channel.on("open")
        def opened():
            channel.send(payload)

        @channel.on("message")
        def message(value):
            if value != payload:
                errors.append("32KiB echo mismatch")
            received.set()

        await peer.setLocalDescription(await peer.createOffer())
        send_sdp(peer.localDescription.sdp)
        answer = await asyncio.wait_for(read_sdp(), 5)
        await peer.setRemoteDescription(RTCSessionDescription(answer, "answer"))
    try:
        await asyncio.wait_for(received.wait(), 10)
        await asyncio.sleep(0.1)
        assert not errors, errors
        if native_offer:
            echoed = await asyncio.wait_for(process.stdout.readline(), 2)
            assert echoed.strip() == b"hello", echoed
        print("PASS aiortc <-> litewebrtc_p2p", "native offer" if native_offer else "native answer + 32KiB", flush=True)
    finally:
        await peer.close()
        if process.returncode is None:
            process.terminate()
        await process.wait()
        stderr = await stderr_task
        if errors or not received.is_set():
            print(stderr, file=sys.stderr)


async def main():
    executable = sys.argv[1] if len(sys.argv) > 1 else "build-rtc/litewebrtc_p2p_echo"
    await run(executable, False)
    await run(executable, True)


if __name__ == "__main__":
    if "--debug" in sys.argv:
        import logging
        logging.basicConfig(level=logging.DEBUG)
    asyncio.run(main())
