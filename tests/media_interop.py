#!/usr/bin/env python3
"""Real encoded frame echo via independent aiortc/PyAV codecs (test only)."""
import asyncio
import sys
from pathlib import Path

from aiortc import RTCBundlePolicy, RTCConfiguration, RTCPeerConnection, RTCSessionDescription
from aiortc.rtcrtpsender import RTCRtpSender

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "sim"))
from test_media import Video, Audio


async def exercise(binary, video, audio, native_offer, automatic=False):
    peer = RTCPeerConnection(RTCConfiguration(iceServers=[], bundlePolicy=RTCBundlePolicy.MAX_BUNDLE))
    proc = await asyncio.create_subprocess_exec(binary, 'offer' if native_offer else 'answer', 'auto' if automatic else video, audio,
        stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE)
    logs = []
    async def stderr():
        while line := await proc.stderr.readline():
            logs.append(line.decode().strip())
    log_task = asyncio.create_task(stderr())
    tasks = []
    counts = dict(video=0, audio=0)
    @peer.on('track')
    def on_track(track):
        async def consume():
            while True:
                frame = await track.recv()
                if track.kind == 'video':
                    assert frame.width == 320 and frame.height == 240
                else:
                    assert frame.samples > 0
                counts[track.kind] += 1
        tasks.append(asyncio.create_task(consume()))
    async def read_sdp():
        lines = []
        while True:
            line = await asyncio.wait_for(proc.stdout.readline(), 8)
            if not line:
                raise RuntimeError('native process exited: ' + '\n'.join(logs))
            if line.strip() == b'.': return b''.join(lines).decode()
            lines.append(line)
    def write_sdp():
        proc.stdin.write(peer.localDescription.sdp.encode() + b'.\n')
    try:
        peer.addTrack(Video())
        peer.addTrack(Audio())
        for t in peer.getTransceivers():
            wanted = 'video/' + video if t.kind == 'video' else 'audio/' + audio
            t.setCodecPreferences([c for c in RTCRtpSender.getCapabilities(t.kind).codecs if c.mimeType.lower() == wanted.lower()])
        if native_offer:
            await peer.setRemoteDescription(RTCSessionDescription(await read_sdp(), 'offer'))
            await peer.setLocalDescription(await peer.createAnswer())
            write_sdp()
        else:
            await peer.setLocalDescription(await peer.createOffer())
            write_sdp()
            await peer.setRemoteDescription(RTCSessionDescription(await read_sdp(), 'answer'))
        deadline = asyncio.get_running_loop().time() + 8
        while (counts['video'] < 6 or counts['audio'] < 12) and asyncio.get_running_loop().time() < deadline:
            await asyncio.sleep(.05)
            if proc.returncode is not None: break
            for task in tasks:
                if task.done(): task.result()
        assert counts['video'] >= 6 and counts['audio'] >= 12, (counts, logs)
        assert any(l.startswith('FRAMES video') for l in logs) and any(l.startswith('FRAMES audio') for l in logs), logs
        print('PASS independent encoded-media echo', video, audio, 'native-offer' if native_offer else 'native-answer', 'preference-list' if automatic else 'singleton-list', counts, flush=True)
    finally:
        await peer.close()
        for task in tasks: task.cancel()
        await asyncio.gather(*tasks, return_exceptions=True)
        if proc.returncode is None: proc.terminate()
        await proc.wait()
        await log_task


async def main():
    binary = str(Path(sys.argv[1]).resolve())
    for video, audio in [('VP8', 'opus'), ('H264', 'opus'), ('VP8', 'PCMA'), ('VP8', 'PCMU'), ('VP8', 'G722')]:
        for native_offer in [False, True]:
            await exercise(binary, video, audio, native_offer)
    for native_offer in [False, True]:
        await exercise(binary, 'VP8', 'PCMU', native_offer, automatic=True)


if __name__ == '__main__': asyncio.run(main())
