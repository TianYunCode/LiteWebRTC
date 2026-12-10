#!/usr/bin/env python3
"""Test-only DeepEye MQTT/DC compatibility shim around the C simulator.

Media, ICE, DTLS, SRTP and SCTP are handled by LiteWebRTC, not Python/aiortc.
No camera/mic, filesystem control, firmware commands, or AI/WSS are implemented.
"""
import argparse
import configparser
import json
import os
from pathlib import Path
import queue
import re
import signal
import subprocess
import threading
import time
import uuid


def field(obj, snake, camel=None, default=""):
    return obj.get(snake, obj.get(camel, default) if camel else default) if isinstance(obj, dict) else default


class Shim:
    def __init__(self, binary, config, send, stop):
        self.binary, self.config, self.publish, self.stop = binary, config, send, stop
        self.device_id = config.get("device", "id", fallback="DeepEye_1001")
        self.server_id = config.get("mqtt", "to_id", fallback="server_001")
        self.namespace = config.get("mqtt", "namespace", fallback="deepEye")
        self.session, self.mode = "", "preview"
        self.process = None
        self.epoch = 0
        self.events = queue.Queue(maxsize=1024)
        self.pending_candidates = {}
        self.seq = 0
        self.control = None
        self.video_on = self.audio_on = False
        self.next_ping = 0
        self.close_deadline = 0
        self.local_candidates = set()
        self.info_sent = False
        self.ack_cache = {}

    def log(self, *items):
        print(time.strftime("%H:%M:%S"), *items, flush=True)

    def envelope(self, kind, action, data):
        self.seq += 1
        result = {"message_id": f"sim-{os.getpid()}-{self.seq}-{uuid.uuid4().hex[:8]}",
                  "namespace": self.namespace, "timestamp": int(time.time()),
                  "from_id": self.device_id, "to_id": self.server_id, "seq": self.seq,
                  "type": kind, "data": data}
        if action:
            result["action"] = action
        return result

    def send(self, kind, action, data, topic="response"):
        self.publish(f"/{self.namespace}/v1/{self.device_id}/{topic}", self.envelope(kind, action, data))

    def heartbeat(self):
        self.send("heartbeat", "", {"real_video": int(self.video_on), "real_audio": int(self.audio_on)}, "heartbeat")

    def signal(self, kind, **extra):
        if not self.session:
            return
        self.send("signaling", "relay", {"session_id": self.session, "signal_type": kind,
                                         "media_mode": self.mode, **extra})

    def command(self, text):
        if self.process and self.process.poll() is None:
            try:
                self.process.stdin.write(text + "\n")
                self.process.stdin.flush()
                return True
            except (BrokenPipeError, OSError):
                pass
        return False

    def dc(self, value, channel=None):
        target = self.control if channel is None else channel
        if target is not None:
            raw = json.dumps(value, separators=(",", ":"), ensure_ascii=False).encode()
            return self.command(f"SEND {target} {raw.hex()}")
        return False

    def halt(self):
        self.epoch += 1
        process, self.process = self.process, None
        if process and process.poll() is None:
            try:
                process.stdin.write("QUIT\n")
                process.stdin.flush()
                process.wait(timeout=3)
            except (BrokenPipeError, subprocess.TimeoutExpired):
                process.terminate()
                try:
                    process.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
        if process:
            self.log("native peer stopped", "status=" + str(process.returncode))
        self.control = None
        self.local_candidates.clear()
        self.ack_cache.clear()
        self.video_on = self.audio_on = False
        self.close_deadline = 0

    def spawn(self, sdp):
        self.halt()
        env = os.environ.copy()
        mappings = {"SIM_STUN_HOST": ("ice", "stun_host"), "SIM_STUN_PORT": ("ice", "stun_port"),
                    "SIM_TURN_HOST": ("ice", "turn_host"), "SIM_TURN_PORT": ("ice", "turn_port"),
                    "SIM_TURN_USER": ("turn", "user"), "SIM_TURN_PASSWORD": ("turn", "password")}
        for key, (section, item) in mappings.items():
            value = self.config.get(section, item, fallback="")
            if value:
                env[key] = value
            else:
                env.pop(key, None)
        codec = self.config.get("sim", "video_codec", fallback="h265")
        self.process = subprocess.Popen([self.binary, self.mode, codec, self.device_id], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, text=True, bufsize=1, env=env)
        process, epoch = self.process, self.epoch
        process.stdin.write(sdp.encode().hex() + "\n")
        process.stdin.flush()

        def reader():
            for line in process.stdout:
                try:
                    self.events.put((epoch, line.strip()), timeout=1)
                except queue.Full:
                    self.log("sim output queue overflow; stopping")
                    self.stop.set()
                    return
            try:
                self.events.put((epoch, f"EXIT {process.wait()}"), timeout=1)
            except queue.Full:
                self.stop.set()

        threading.Thread(target=reader, daemon=True).start()
        self.log("creating native peer", self.session, self.mode, "outbound=" + codec)

    def server_info(self, data):
        servers = field(data, "ice_servers", "iceServers", [])
        if not isinstance(servers, list):
            return
        for server in servers[:16]:
            if not isinstance(server, dict):
                continue
            urls = server.get("urls", [])
            if isinstance(urls, str):
                urls = [urls]
            if not isinstance(urls, list):
                continue
            for url in urls[:8]:
                if not isinstance(url, str):
                    continue
                protocol, sep, endpoint = url.partition(":")
                if not sep or protocol not in ("stun", "turn"):
                    continue
                endpoint, _, options = endpoint.lstrip("/").partition("?")
                if protocol == "turn" and (not isinstance(server.get("username"), str) or not server["username"] or
                        not isinstance(server.get("credential"), str) or not server["credential"] or
                        options not in ("", "transport=udp")):
                    continue
                host, sep, port = endpoint.partition(":")
                if (not re.fullmatch(r"[A-Za-z0-9.-]{1,253}", host) or
                    (sep and (not re.fullmatch(r"[0-9]{1,5}", port) or not 0 < int(port) < 65536))):
                    continue
                if not self.config.has_section("ice"):
                    self.config.add_section("ice")
                self.config.set("ice", protocol + "_host", host)
                self.config.set("ice", protocol + "_port", port if sep else "3478")
                if protocol == "turn" and server.get("username"):
                    if not self.config.has_section("turn"):
                        self.config.add_section("turn")
                    self.config.set("turn", "user", server["username"])
                    self.config.set("turn", "password", server.get("credential", ""))
                self.log("next-session ICE from server_info:", protocol, host, port if sep else 3478)

    def downlink(self, root):
        if field(root, "to_id", "toId") not in ("", self.device_id):
            return
        kind, action = field(root, "type"), field(root, "action")
        data = root.get("data", {})
        if not isinstance(data, dict):
            return
        if kind == "sim_online":
            user_id = field(data, "user_id")
            if user_id and not self.info_sent:
                self.send("devices", "info", {"userId": user_id, "user_id": user_id,
                    "version": "LiteWebRTC-sim", "sdcard_mount": "0", "resolutions": [[320, 240]]})
                self.info_sent = True
            return
        if kind == "devices" and action == "server_info":
            if (self.config.getboolean("sim", "accept_server_ice", fallback=False) and
                field(root, "from_id", "fromId") == self.server_id):
                self.server_info(data)
            return
        if kind == "control":
            self.control_request(root, mqtt=True)
            return
        if kind != "signaling" or action != "relay":
            return
        st = field(data, "signal_type", "signalType")
        sid = field(data, "session_id", "sessionId")
        mode = field(data, "media_mode", "mediaMode", "preview")
        if not all(isinstance(v, str) for v in (st, sid, mode)) or len(sid) > 128:
            return
        self.log("signal", st, "session=" + sid, "mode=" + mode)
        if st == "invite" and sid:
            if self.session and self.session != sid:
                self.halt()
            self.session, self.mode = sid, "call"
            self.signal("accept")  # test device auto-answers
        elif st == "offer" and sid and isinstance(data.get("sdp"), str):
            if len(data["sdp"].encode()) > 8191 or mode not in ("preview", "call"):
                self.log("unsupported offer: only preview/call supported")
                return
            if self.session == sid and self.process and self.process.poll() is None:
                return
            self.session, self.mode = sid, mode
            self.spawn(data["sdp"])
            for candidate in self.pending_candidates.pop(sid, []):
                self.command("CANDIDATE " + candidate)
        elif st == "candidate" and sid:
            candidate = data.get("candidate", "")
            if isinstance(candidate, str):
                try:
                    candidate = json.loads(candidate)
                except json.JSONDecodeError:
                    candidate = {"candidate": candidate}
            if isinstance(candidate, dict):
                candidate = candidate.get("candidate", "")
            if isinstance(candidate, str) and candidate and len(candidate) < 256 and not any(c in candidate for c in "\r\n\0"):
                if sid == self.session and self.process:
                    self.command("CANDIDATE " + candidate)
                elif sid in self.pending_candidates or len(self.pending_candidates) < 4:
                    entries = self.pending_candidates.setdefault(sid, [])
                    if len(entries) < 64 and candidate not in entries:
                        entries.append(candidate)
        elif st in ("hangup", "reject", "busy", "no_answer", "timeout", "bye") and sid == self.session:
            self.halt()
            self.session = ""

    def control_request(self, root, channel=None, mqtt=False):
        data = root.get("data", {})
        action = root.get("action", field(data, "action"))
        sid = field(root, "session_id", "sessionId")
        if not isinstance(action, str) or not isinstance(sid, str):
            return
        request_id = field(root, "message_id", "messageId")
        cache_key = (sid, request_id, action, mqtt)
        if isinstance(request_id, str) and request_id and cache_key in self.ack_cache:
            ack = self.ack_cache[cache_key]
            if mqtt:
                self.publish(f"/{self.namespace}/v1/{self.device_id}/response", ack)
            else:
                self.dc(ack, channel)
            return
        addressed = field(root, "to_id", "toId") in ("", self.device_id)
        valid = addressed and self.process is not None and (sid == self.session or (mqtt and not sid))
        code, message = (200, "ok") if valid else (409, "session mismatch")
        if valid and action in ("real_video_on", "real_video_off", "real_audio_on", "real_audio_off"):
            video = action.startswith("real_video")
            value = action.endswith("_on")
            if video:
                self.video_on = value
            else:
                self.audio_on = value
            self.command(("VIDEO " if video else "AUDIO ") + str(int(value)))
        elif valid and action in ("video_quality_hd", "video_quality_sd"):
            message = "synthetic source remains 320x240"
        elif valid:
            code, message = 501, "not implemented by transport-only simulator"
        snake = mqtt or "message_id" in root
        names = ["message_id", "from_id", "to_id", "session_id"] if snake else ["messageId", "fromId", "toId", "sessionId"]
        ack = {"type": "control", "action": action, names[0]: field(root, "message_id", "messageId"),
               names[1]: self.device_id, names[2]: field(root, "from_id", "fromId", "app"),
               names[3]: sid, "timestamp": int(time.time()), "code": code, "message": message,
               "ack": {"code": code, "msg": message}, "data": {}}
        if isinstance(request_id, str) and request_id:
            if len(self.ack_cache) >= 128:
                self.ack_cache.pop(next(iter(self.ack_cache)))
            self.ack_cache[cache_key] = ack
        if mqtt:
            self.publish(f"/{self.namespace}/v1/{self.device_id}/response", ack)
        else:
            self.dc(ack, channel)
            self.device_state()

    def device_state(self):
        self.dc({"type": "device_state", "fromId": self.device_id, "toId": "app",
                 "sessionId": self.session, "data": {"recording": False,
                  "videoEnabled": self.video_on, "audioEnabled": self.audio_on,
                  "videoHighDefinition": False}})

    def dc_message(self, channel, root):
        if not isinstance(root, dict) or channel != self.control:
            return
        kind, data = root.get("type"), root.get("data", {})
        if kind == "control":
            self.control_request(root, channel)
        elif kind == "keepalive" and isinstance(data, dict):
            if data.get("kind") == "ping":
                self.dc({"type": "keepalive", "fromId": self.device_id, "toId": "app",
                         "data": {"kind": "pong", "seq": data.get("seq", 0)}}, channel)
        elif kind == "signaling" and isinstance(data, dict):
            st = field(data, "signal_type", "signalType")
            sid = field(data, "session_id", "sessionId", self.session)
            if sid != self.session:
                return
            if st == "bye":
                self.dc({"type": "signaling", "action": "relay", "fromId": self.device_id,
                         "toId": "app", "data": {"sessionId": self.session, "signalType": "bye_ack",
                         "byeId": field(data, "bye_id", "byeId"), "from": "device"}}, channel)
                self.close_deadline = time.monotonic() + 0.3
            elif st == "hangup":
                self.halt()
                self.session = ""

    def answer_candidates(self, sdp, initial):
        lines = sdp.splitlines()
        bundle = next((line[15:].split() for line in lines if line.startswith("a=group:BUNDLE ")), [])
        if not bundle:
            return
        for line in lines:
            if not line.startswith("a=candidate:") or line in self.local_candidates:
                continue
            self.local_candidates.add(line)
            if not initial:
                self.signal("candidate", candidate=json.dumps({"candidate": line[2:], "sdp_mid": bundle[0]}, separators=(",", ":")))

    def drain(self):
        for _ in range(256):
            try:
                epoch, line = self.events.get_nowait()
            except queue.Empty:
                break
            if epoch != self.epoch:
                continue
            if line.startswith("ANSWER "):
                sdp = bytes.fromhex(line.split(" ", 2)[2]).decode()
                self.answer_candidates(sdp, True)
                self.signal("answer", sdp=sdp)
                self.log("answer published", len(sdp), "bytes")
            elif line.startswith("ICE "):
                self.answer_candidates(bytes.fromhex(line.split(" ", 2)[2]).decode(), False)
            elif line.startswith("CHANNEL "):
                _, number, label = line.split(" ", 2)
                label = bytes.fromhex(label).decode()
                if label == "device-control":
                    self.control = int(number)
                    self.device_state()
                self.log("channel open", number, label)
            elif line.startswith("TEXT "):
                _, channel, raw = line.split(" ", 2)
                try:
                    self.dc_message(int(channel), json.loads(bytes.fromhex(raw).decode()))
                except (ValueError, TypeError, KeyError):
                    self.log("ignored invalid DC JSON")
            elif line.startswith("EXIT "):
                self.log("native process", line)
                self.halt()
                self.session = ""
            elif line.startswith("STATE 3 "):
                self.signal("hangup", reason="sim_transport_failed")
                self.log(line)
            else:
                self.log(line)
        now = time.monotonic()
        if self.close_deadline and now >= self.close_deadline:
            self.halt()
            self.session = ""
        if self.control is not None and now >= self.next_ping:
            self.next_ping = now + 2
            self.dc({"type": "keepalive", "fromId": self.device_id, "toId": "app",
                     "data": {"kind": "ping", "seq": int(now * 1000)}})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--config", required=True)
    parser.add_argument("--credentials", help="read only MQTT and TURN user/password from an existing ini")
    parser.add_argument("--binary", default="build/deep_eye_sim")
    parser.add_argument("--confirm-same-device-offline", action="store_true",
                        help="required: this process publishes the existing device identity")
    args = parser.parse_args()
    if not args.confirm_same_device_offline:
        parser.error("stop the real device or its MQTT first, then pass --confirm-same-device-offline")
    import paho.mqtt.client as mqtt
    config = configparser.ConfigParser(interpolation=None)
    if not config.read(args.config):
        parser.error("cannot read config")
    if args.credentials:
        source = configparser.ConfigParser(interpolation=None)
        if not source.read(args.credentials):
            parser.error("cannot read credentials file")
        for section in ("mqtt", "turn"):
            if not config.has_section(section):
                config.add_section(section)
            for key in ("user", "password"):
                if source.has_option(section, key):
                    config.set(section, key, source.get(section, key))
    stop = threading.Event()
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    signal.signal(signal.SIGTERM, lambda *_: stop.set())
    incoming = queue.Queue(maxsize=256)
    device_id = config.get("device", "id", fallback="DeepEye_1001")
    if not Path(args.binary).is_file():
        parser.error("build deep_eye_sim first, or specify --binary")
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,64}", device_id) or not re.fullmatch(
        r"[A-Za-z0-9_.-]{1,64}", config.get("mqtt", "namespace", fallback="deepEye")):
        parser.error("invalid device ID or MQTT namespace")
    if config.get("sim", "video_codec", fallback="h265") not in ("h264", "h265"):
        parser.error("video_codec must be h264 or h265")
    if config.getboolean("mqtt", "tls", fallback=False):
        parser.error("this example supports only the current test broker's MQTT/TCP profile")
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=device_id + "-DeepEye", clean_session=True)
    username = config.get("mqtt", "user", fallback="")
    if username:
        client.username_pw_set(username, config.get("mqtt", "password", fallback=""))
    online = threading.Event()

    def publish(topic, root):
        info = client.publish(topic, json.dumps(root, separators=(",", ":")), qos=1)
        if info.rc:
            print("MQTT publish not accepted", info.rc, flush=True)

    shim = Shim(str(Path(args.binary).resolve()), config, publish, stop)

    def connected(c, userdata, flags, reason, properties):
        if reason.is_failure:
            shim.log("MQTT rejected", reason)
            stop.set()
            return
        c.subscribe(f"/{shim.namespace}/v1/{device_id}/command", qos=1)
        c.subscribe(f"/{shim.namespace}/v1/all/broadcast", qos=0)
        online.set()
        shim.log("MQTT connected as", device_id)
        user_id = config.get("device", "user_id", fallback="")
        if user_id:
            try:
                incoming.put_nowait({"type": "sim_online", "data": {"user_id": user_id}})
            except queue.Full:
                stop.set()

    def received(c, userdata, message):
        if len(message.payload) > 32768:
            return
        try:
            obj = json.loads(message.payload)
            if isinstance(obj, dict):
                incoming.put_nowait(obj)
        except (ValueError, queue.Full):
            pass

    client.on_connect = connected
    client.on_message = received
    client.on_disconnect = lambda *_: online.clear()
    client.connect(config.get("mqtt", "host"), config.getint("mqtt", "port"), 30)
    client.loop_start()
    next_heartbeat = 0
    try:
        while not stop.wait(0.01):
            now = time.monotonic()
            if online.is_set() and now >= next_heartbeat:
                shim.heartbeat()
                next_heartbeat = now + 30
            for _ in range(64):
                try:
                    item = incoming.get_nowait()
                    shim.downlink(item)
                except queue.Empty:
                    break
            shim.drain()
    finally:
        shim.halt()
        client.disconnect()
        client.loop_stop()


if __name__ == "__main__":
    main()
