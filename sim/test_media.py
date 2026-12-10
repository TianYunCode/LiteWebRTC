#!/usr/bin/env python3
"""Independent aiortc preview/call test. No real broker/device/camera/mic."""
import asyncio
import configparser
import importlib.util
import json
import hashlib
import os
import queue
import socket
import subprocess
import sys
import tempfile
import threading
import time
from fractions import Fraction
from pathlib import Path

import av
from aiortc import RTCBundlePolicy, RTCConfiguration, RTCPeerConnection, RTCSessionDescription, VideoStreamTrack, AudioStreamTrack
from aiortc.rtcrtpsender import RTCRtpSender
from aiortc.sdp import candidate_from_sdp

ROOT = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("sim_shim", ROOT / "run_device.py")
shim_module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(shim_module)


class Video(VideoStreamTrack):
    async def recv(self):
        pts, time_base = await self.next_timestamp()
        frame = av.VideoFrame(320, 240, "yuv420p")
        for index, plane in enumerate(frame.planes):
            plane.update(bytes([80 + (pts // 3000 % 80) if index == 0 else 128]) * plane.buffer_size)
        frame.pts, frame.time_base = pts, time_base
        return frame


class Audio(AudioStreamTrack):
    def __init__(self):
        super().__init__()
        self.pts = 0
        self.started = None

    async def recv(self):
        now = time.monotonic()
        if self.started is None:
            self.started = now
        delay = self.started + self.pts / 48000 - now
        if delay > 0:
            await asyncio.sleep(delay)
        frame = av.AudioFrame(format="s16", layout="mono", samples=960)
        frame.planes[0].update(bytes(frame.planes[0].buffer_size))
        frame.sample_rate, frame.pts, frame.time_base = 48000, self.pts, Fraction(1, 48000)
        self.pts += 960
        return frame


async def exercise(binary, mode, codec="h264", mqtt_port=None):
    sent, logs = [], []
    config = configparser.ConfigParser(interpolation=None)
    config.read_dict({"device": {"id": "DeepEye_1001"}, "sim": {"video_codec": codec}, "mqtt": {}})
    def publish(topic, root):
        sent.append((topic, root))
    stop = threading.Event()
    shim = shim_module.Shim(str(Path(binary).resolve()), config, publish, stop)
    shim.log = lambda *args: logs.append(" ".join(map(str, args)))
    peer = RTCPeerConnection(RTCConfiguration(iceServers=[], bundlePolicy=RTCBundlePolicy.MAX_BUNDLE))
    counts = {"video": 0, "audio": 0}
    video_pixels = set()
    video_timestamps = set()
    tasks = []
    received = []
    being_closed = asyncio.Event()
    opened = asyncio.Event()
    channel = None
    sid = "sim-test-" + mode

    def control(action):
        channel.send(json.dumps({"type": "control", "action": action, "messageId": action,
                                 "fromId": "app", "toId": "DeepEye_1001", "sessionId": sid, "data": {}}))

    def on_open():
        opened.set()
        control("real_video_on")
        control("real_audio_on")

    def on_message(value):
        root = json.loads(value)
        received.append(root)
        if root.get("type") == "keepalive" and root.get("data", {}).get("kind") == "ping":
            channel.send(json.dumps({"type": "keepalive", "data": {"kind": "pong", "seq": root["data"]["seq"]}}))
        if root.get("data", {}).get("signalType") == "bye_ack":
            being_closed.set()

    @peer.on("track")
    def on_track(track):
        async def consume():
            while True:
                frame = await track.recv()
                if track.kind == "video":
                    assert frame.width == 320 and frame.height == 240
                    # Hash visible RGB rows only; decoder padding is not picture content.
                    rgb = frame.reformat(format="rgb24")
                    plane = rgb.planes[0]
                    pixels = bytes(plane)
                    video_pixels.add(hashlib.sha256(b"".join(
                        pixels[i * plane.line_size:i * plane.line_size + rgb.width * 3]
                        for i in range(rgb.height))).digest())
                    video_timestamps.add(frame.pts)
                else:
                    assert frame.samples > 0
                counts[track.kind] += 1
        tasks.append(asyncio.create_task(consume()))

    if mode == "call":
        peer.addTrack(Video())
        peer.addTrack(Audio())
    else:
        peer.addTransceiver("video", direction="recvonly")
        peer.addTransceiver("audio", direction="recvonly")
    channel = peer.createDataChannel("device-control")
    channel.on("open", on_open)
    channel.on("message", on_message)
    for t in peer.getTransceivers():
        codecs = ["video/H264", "video/H265"] if codec == "h265" and t.kind == "video" else ["video/H264"] if t.kind == "video" else ["audio/opus"]
        t.setCodecPreferences([c for c in RTCRtpSender.getCapabilities(t.kind).codecs if c.mimeType in codecs])
    if codec == "h265" and mode == "call":
        # aiortc sends the first answer codec; choose its existing H264 encoder
        # for the uplink while keeping H265 in the independently decoded downlink.
        video_sender = next(t.sender for t in peer.getTransceivers() if t.kind == "video")
        original_send = video_sender.send

        async def h264_uplink(parameters):
            parameters.codecs.sort(key=lambda c: c.mimeType.lower() != "video/h264")
            return await original_send(parameters)
        video_sender.send = h264_uplink
    await peer.setLocalDescription(await peer.createOffer())
    offer = {"type": "signaling", "action": "relay", "to_id": "DeepEye_1001",
             "data": {"signal_type": "offer", "session_id": sid, "media_mode": mode,
                      "sdp": peer.localDescription.sdp}}
    app_mqtt = daemon = temporary = None
    if mqtt_port is None:
        shim.downlink(offer)
    else:
        import paho.mqtt.client as mqtt
        temporary = tempfile.TemporaryDirectory(prefix="lite-mqtt-device-")
        config.set("mqtt", "host", "127.0.0.1")
        config.set("mqtt", "port", str(mqtt_port))
        conf = Path(temporary.name) / "test.ini"
        with conf.open("w") as output:
            config.write(output)
        inbox = queue.Queue()
        subscribed = threading.Event()
        app_mqtt = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
        prefix = "/deepEye/v1/DeepEye_1001/"
        app_mqtt.on_connect = lambda c, *_: c.subscribe([(prefix + "response", 1), (prefix + "heartbeat", 1)])
        app_mqtt.on_subscribe = lambda *_: subscribed.set()
        app_mqtt.on_message = lambda c, u, m: inbox.put((m.topic, json.loads(m.payload)))
        app_mqtt.connect("127.0.0.1", mqtt_port, 10)
        app_mqtt.loop_start()
        if not await asyncio.to_thread(subscribed.wait, 3):
            app_mqtt.disconnect(); app_mqtt.loop_stop(); temporary.cleanup()
            raise RuntimeError("test app did not subscribe")
        daemon = await asyncio.create_subprocess_exec(sys.executable, str(ROOT / "run_device.py"),
            "--config", str(conf), "--binary", str(Path(binary).resolve()), "--confirm-same-device-offline",
            stdout=asyncio.subprocess.PIPE)

        async def drain_logs():
            while line := await daemon.stdout.readline():
                logs.append(line.decode().strip())
        tasks.append(asyncio.create_task(drain_logs()))
    deadline = time.monotonic() + 12
    answer = False
    cursor = 0
    initial_offer_sent = False
    async def until(predicate, seconds):
        until_time = time.monotonic() + seconds
        while not predicate() and time.monotonic() < until_time:
            if app_mqtt is None:
                shim.drain()
            if peer.connectionState == "failed":
                raise AssertionError("independent peer failed")
            await asyncio.sleep(0.01)
        assert predicate(), (counts, received[-10:], logs[-12:])

    try:
        while time.monotonic() < deadline:
            for task in tasks:
                if task.done() and not task.cancelled() and task.exception():
                    raise task.exception()
            if app_mqtt is None:
                shim.drain()
            else:
                while True:
                    try:
                        topic, root = inbox.get_nowait()
                    except queue.Empty:
                        break
                    assert root["from_id"] == "DeepEye_1001"
                    if topic.endswith("/heartbeat"):
                        assert root["data"] == {"real_video": 0, "real_audio": 0}
                        if not initial_offer_sent:
                            initial_offer_sent = True
                            data = {"signal_type": "invite", "session_id": sid, "media_mode": "call"}
                            request = {**offer, "data": data} if mode == "call" else offer
                            app_mqtt.publish(prefix + "command", json.dumps(request), qos=1)
                    else:
                        sent.append((topic, root))
            while cursor < len(sent):
                topic, root = sent[cursor]
                cursor += 1
                assert topic == "/deepEye/v1/DeepEye_1001/response"
                assert root["from_id"] == "DeepEye_1001"
                data = root["data"]
                if data.get("signal_type") == "accept" and app_mqtt is not None:
                    assert data["session_id"] == sid
                    app_mqtt.publish(prefix + "command", json.dumps(offer), qos=1)
                elif data.get("signal_type") == "answer":
                    if os.getenv("SIM_TRACE"):
                        print("ANSWER", data["sdp"], file=sys.stderr)
                    if codec == "h265":
                        assert "a=rtpmap:105 H265/90000" in data["sdp"]
                        assert "a=rtpmap:111 opus/48000/2" in data["sdp"]
                        if mode == "call":
                            assert "a=rtpmap:104 H264/90000" in data["sdp"]
                    await peer.setRemoteDescription(RTCSessionDescription(data["sdp"], "answer"))
                    answer = True
                elif data.get("signal_type") == "candidate" and answer:
                    raw = json.loads(data["candidate"])
                    candidate = candidate_from_sdp(raw["candidate"].removeprefix("candidate:"))
                    candidate.sdpMid = raw["sdp_mid"]
                    await peer.addIceCandidate(candidate)
            if counts["video"] >= 10 and counts["audio"] >= 20 and any("STATS" in s for s in logs):
                if mode != "call" or any("video_rx_bytes=" in s and "video_rx_bytes=0 " not in s and
                    "audio_rx_bytes=0 " not in s for s in logs):
                    break
            if peer.connectionState == "failed":
                raise AssertionError("independent peer failed")
            await asyncio.sleep(0.005)
        assert answer and opened.is_set(), logs
        assert counts["video"] >= 10 and counts["audio"] >= 20, (counts, logs)
        assert len(video_pixels) >= 8 and len(video_timestamps) >= 8, ("static/repeated video", counts, len(video_pixels), logs)
        assert any(r.get("action") == "real_video_on" and r.get("code") == 200 for r in received), received
        assert any(r.get("action") == "real_audio_on" and r.get("code") == 200 for r in received), received
        if mode == "call":
            assert any("video_rx_bytes=" in s and "video_rx_bytes=0 " not in s and "audio_rx_bytes=0 " not in s for s in logs), logs
        if mode == "preview" and codec == "h265" and app_mqtt is not None:
            control("real_video_off")
            control("real_audio_off")
            await until(lambda: all(any(r.get("action") == key and r.get("code") == 200 for r in received)
                                    for key in ("real_video_off", "real_audio_off")), 2)
            # Wait for an entire reporting interval at zero, not just an ACK.
            cut = len(logs)
            await until(lambda: any("video_tx_bytes=0 audio_tx_bytes=0 " in s for s in logs[cut:]), 3)
            previous = counts.copy()
            # New message IDs distinguish an intentional reopen from a retry.
            for track in ("video", "audio"):
                action = f"real_{track}_on"
                channel.send(json.dumps({"type": "control", "action": action, "messageId": action + "-again",
                    "fromId": "app", "toId": "DeepEye_1001", "sessionId": sid, "data": {}}))
            await until(lambda: counts["video"] > previous["video"] and counts["audio"] > previous["audio"], 3)
            print("PASS MQTT track switches, idle byte counters and media resumption", flush=True)
        channel.send(json.dumps({"type": "signaling", "data": {"sessionId": sid, "signalType": "bye", "byeId": "test-bye"}}))
        await until(being_closed.is_set, 2)
        await until(lambda: any("native peer stopped status=0" in s for s in logs), 4)
        print("PASS simulator", "MQTT" if app_mqtt else "in-process signaling", mode, codec,
              "decoded", counts, "distinct_video_frames", len(video_pixels), "stats", [s for s in logs if "STATS" in s][-1], flush=True)
    except Exception:
        print("\n".join(logs), file=sys.stderr)
        raise
    finally:
        shim.halt()
        if daemon is not None and daemon.returncode is None:
            daemon.terminate()
            try:
                await asyncio.wait_for(daemon.wait(), 5)
            except asyncio.TimeoutError:
                daemon.kill()
                await daemon.wait()
        if app_mqtt is not None:
            app_mqtt.disconnect()
            app_mqtt.loop_stop()
        if temporary is not None:
            temporary.cleanup()
        await peer.close()
        for task in tasks:
            task.cancel()
        await asyncio.gather(*tasks, return_exceptions=True)


async def main():
    binary = sys.argv[1] if len(sys.argv) > 1 else "build/deep_eye_sim"
    for mode in ("preview", "call", "preview"):
        await exercise(binary, mode)
    from test_h265_adapter import enable
    enable()
    for mode in ("preview", "call"):
        await exercise(binary, mode, "h265")
    broker_executable = os.getenv("SIM_MOSQUITTO")
    if broker_executable:
        import paho.mqtt.client  # fail before starting children if not installed
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            mqtt_port = sock.getsockname()[1]
        with tempfile.TemporaryDirectory(prefix="lite-mqtt-broker-") as folder:
            conf = Path(folder) / "mosquitto.conf"
            conf.write_text(f"listener {mqtt_port} 127.0.0.1\nallow_anonymous true\npersistence false\n")
            env = os.environ.copy()
            libdir = Path(broker_executable).resolve().parents[1] / "lib" / "x86_64-linux-gnu"
            if libdir.is_dir():
                env["LD_LIBRARY_PATH"] = str(libdir) + (":" + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else "")
            broker = subprocess.Popen([broker_executable, "-c", str(conf)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
            try:
                for _ in range(100):
                    try:
                        with socket.create_connection(("127.0.0.1", mqtt_port), timeout=0.1):
                            break
                    except OSError:
                        await asyncio.sleep(0.02)
                else:
                    raise RuntimeError("local Mosquitto did not start")
                for mode in ("preview", "call"):
                    await exercise(binary, mode, "h265", mqtt_port)
            finally:
                if broker.poll() is None:
                    broker.terminate()
                    broker.wait(timeout=5)


if __name__ == "__main__":
    if os.getenv("SIM_TRACE"):
        import logging
        logging.basicConfig(level=logging.DEBUG)
    asyncio.run(main())
