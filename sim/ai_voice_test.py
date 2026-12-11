#!/usr/bin/env python3
"""DeepEye Opus-v2 application probe over the real litewebrtc_ws C bridge.

Only speech synthesis/Opus/application protocol/HTTPS ticket are in Python.
WS/WSS, framing, TLS verification, buffering and close run in litewebrtc_ws_ai_voice_probe.
No microphone, playback, or captured speech is used.
"""
import argparse
import asyncio
import configparser
import ctypes
import ctypes.util
import json
import os
from pathlib import Path
import struct
import subprocess
import time
import urllib.request
import uuid
import wave

if not __debug__:
    raise RuntimeError("run this validation probe without Python -O")


class Opus:
    def __init__(self):
        self.lib = ctypes.CDLL(ctypes.util.find_library("opus") or "libopus.so.0")
        lib = self.lib
        lib.opus_encoder_create.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
        lib.opus_encoder_create.restype = ctypes.c_void_p
        lib.opus_encoder_destroy.argtypes = [ctypes.c_void_p]
        lib.opus_encoder_ctl.argtypes = [ctypes.c_void_p, ctypes.c_int]
        lib.opus_encode.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int16), ctypes.c_int,
                                   ctypes.POINTER(ctypes.c_ubyte), ctypes.c_int]
        lib.opus_packet_get_nb_channels.argtypes = [ctypes.POINTER(ctypes.c_ubyte)]
        lib.opus_packet_get_nb_samples.argtypes = [ctypes.POINTER(ctypes.c_ubyte), ctypes.c_int, ctypes.c_int]
        lib.opus_decoder_create.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
        lib.opus_decoder_create.restype = ctypes.c_void_p
        lib.opus_decoder_destroy.argtypes = [ctypes.c_void_p]
        lib.opus_decode.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_ubyte), ctypes.c_int,
                                   ctypes.POINTER(ctypes.c_int16), ctypes.c_int, ctypes.c_int]

    def encode(self, pcm, samples=320, maximum=160):
        error = ctypes.c_int()
        encoder = self.lib.opus_encoder_create(16000, 1, 2048, ctypes.byref(error))
        assert encoder and error.value == 0
        try:
            for request, value in [(4002, 20000), (4010, 2), (4012, 0), (4016, 0)]:
                assert self.lib.opus_encoder_ctl(encoder, request, value) == 0
            skip = ctypes.c_int()
            assert self.lib.opus_encoder_ctl(encoder, 4027, ctypes.byref(skip)) == 0
            assert 1 <= skip.value <= 319
            source = pcm + bytes(skip.value * 2)
            trim = (-(len(source) // 2)) % samples
            source += bytes(trim * 2)
            packets = []
            for at in range(0, len(source), samples * 2):
                frame = (ctypes.c_int16 * samples).from_buffer_copy(source[at:at + samples * 2])
                target = (ctypes.c_ubyte * maximum)()
                n = self.lib.opus_encode(encoder, frame, samples, target, maximum)
                assert 0 < n <= maximum, n
                packets.append(bytes(target[:n]))
            return packets, skip.value, trim
        finally:
            self.lib.opus_encoder_destroy(encoder)

    def decoder(self):
        error = ctypes.c_int()
        decoder = self.lib.opus_decoder_create(16000, 1, ctypes.byref(error))
        assert decoder and error.value == 0
        return decoder

    def decode(self, decoder, packet, samples):
        source = (ctypes.c_ubyte * len(packet)).from_buffer_copy(packet)
        assert self.lib.opus_packet_get_nb_channels(source) == 1
        assert self.lib.opus_packet_get_nb_samples(source, len(packet), 16000) == samples
        pcm = (ctypes.c_int16 * samples)()
        assert self.lib.opus_decode(decoder, source, len(packet), pcm, samples, 0) == samples


def pack_audio(voice, packets, *, down=False, last=False, trim=0):
    ident = voice.encode("ascii")
    assert 0 < len(ident) <= 255 and 1 <= len(packets) <= (2 if down else 4)
    body = ident + bytes((int(last), len(packets)))
    if last:
        body += struct.pack("!H", trim)
    body += b"".join(struct.pack("!H", len(p)) + p for p in packets)
    return bytes((0x22, 0xb0 if down else 0x20, 1, len(ident))) + struct.pack("!I", len(body)) + body


def unpack_audio(data, *, down=True):
    assert 12 <= len(data) <= (1295 if down else 915)
    assert data[:3] == bytes((0x22, 0xb0 if down else 0x20, 1)) and data[3]
    assert int.from_bytes(data[4:8], "big") == len(data) - 8
    ident = data[8:8 + data[3]].decode("ascii")
    assert "\x00" not in ident
    at = 8 + data[3]
    flags, count = data[at:at + 2]
    assert flags in (0, 1) and 1 <= count <= (2 if down else 4)
    at += 2
    trim = 0
    if flags:
        trim = int.from_bytes(data[at:at + 2], "big")
        at += 2
        assert trim < (960 if down else 320)
    packets = []
    for _ in range(count):
        assert at + 2 <= len(data)
        n = int.from_bytes(data[at:at + 2], "big")
        at += 2
        assert 0 < n <= (512 if down else 160) and at + n <= len(data)
        packets.append(data[at:at + n])
        at += n
    assert at == len(data)
    return ident, packets, bool(flags), trim


class Bridge:
    def __init__(self, process):
        self.process = process
        self.events = asyncio.Queue(128)
        self.acks = asyncio.Queue(128)
        self.errors = []
        self.close_code = None
        self.reader = asyncio.create_task(self.read())
        self.stderr = asyncio.create_task(self.drain_stderr())

    async def drain_stderr(self):
        # Do not log headers, tickets or arbitrary TLS diagnostics.
        errors = await self.process.stderr.read()
        if b"AddressSanitizer" in errors or b"runtime error:" in errors:
            self.errors.append("sanitizer failure")

    async def read(self):
        try:
            while line := await self.process.stdout.readline():
                value = line.decode().strip()
                if value.startswith("SENT "):
                    await self.acks.put(int(value[5:]))
                elif value.startswith(("T ", "B ")):
                    raw = bytes.fromhex(value[2:])
                    await self.events.put(raw if value[0] == "B" else json.loads(raw))
                elif value.startswith("STATE "):
                    state, reason = map(int, value.split()[1:])
                    if state == 2:
                        await self.events.put({"type": "_open"})
                    elif state >= 4:
                        await self.events.put({"type": "_closed", "reason": reason})
                elif value.startswith("CREATE_ERROR"):
                    self.errors.append(value)
                elif value.startswith("TLS_ERROR"):
                    self.errors.append(value)
                elif value.startswith("TOTAL "):
                    self.close_code = int(value.rsplit("close=", 1)[1])
            await self.events.put({"type": "_eof"})
        except Exception as exc:
            self.errors.append(type(exc).__name__)
            await self.events.put({"type": "_eof"})

    @classmethod
    async def connect(cls, binary, url, token="", ca=None):
        env = os.environ.copy()
        if token:
            env["LITEWEBRTC_WS_BEARER"] = token
        else:
            env.pop("LITEWEBRTC_WS_BEARER", None)
        process = await asyncio.create_subprocess_exec(str(Path(binary).resolve()), url, *([str(ca)] if ca else []),
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
            limit=65536, env=env)
        self = cls(process)
        try:
            result = await self.recv(15)
            assert result.get("type") == "_open", ("WS did not open", self.errors, result)
            print("AI_WS_OPEN transport=LiteWebRTC", flush=True)
            return self
        except BaseException:
            try:
                await self.close()
            except AssertionError:
                print("WS_DIAGNOSTIC", self.errors, flush=True)
            raise

    async def send(self, value):
        raw = value if isinstance(value, bytes) else json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode()
        line = (b"B " if isinstance(value, bytes) else b"T ") + raw.hex().encode() + b"\n"
        deadline = time.monotonic() + 5
        while True:
            self.process.stdin.write(line)
            await self.process.stdin.drain()
            rc = await asyncio.wait_for(self.acks.get(), 5)
            if not rc:
                return
            if rc != -3 or time.monotonic() >= deadline:
                raise RuntimeError(f"litewebrtc_ws send rc={rc}")
            await asyncio.sleep(0.01)

    async def control(self, kind, payload=None):
        await self.send({"type": kind, **({"payload": payload} if payload is not None else {})})

    async def recv(self, timeout=0.1):
        return await asyncio.wait_for(self.events.get(), timeout)

    async def close(self, expected_exit=0):
        if self.process.returncode is None:
            try:
                self.process.stdin.write(b"Q\n")
                await self.process.stdin.drain()
                await asyncio.wait_for(self.process.wait(), 4)
            except (BrokenPipeError, ConnectionResetError, asyncio.TimeoutError):
                if self.process.returncode is None:
                    self.process.terminate()
                    try:
                        await asyncio.wait_for(self.process.wait(), 2)
                    except asyncio.TimeoutError:
                        self.process.kill()
                        await self.process.wait()
        try:
            await asyncio.wait_for(self.reader, 2)
        finally:
            await self.stderr
        assert not self.errors, self.errors
        assert self.process.returncode == expected_exit, ("bridge process failed", self.process.returncode)
        if expected_exit == 0:
            assert self.close_code == 1000, ("missing normal WS Close acknowledgement", self.close_code)


def audio_format(ms, maximum, skip=None):
    return {"version": 2, "codec": "opus", "sampleRate": 16000, "channels": 1,
            "packetMs": ms, "maxPacketBytes": maximum, **({"preSkipSamples": skip} if skip is not None else {})}


class Conversation:
    def __init__(self, bridge, opus, product="智能玩具", deployment="asr-ecloud-realtime"):
        self.bridge, self.opus = bridge, opus
        self.product, self.deployment = product, deployment
        self.conversation = ""
        self.cancelled = {}
        self.cancel_acks = set()
        self.stale = 0

    async def turn(self, packets, skip, trim, *, interrupt=False):
        voice = "lite_" + uuid.uuid4().hex[:20]
        stream = voice + "_audio"
        await self.bridge.control("asr_open", {"voiceId": voice, "streamId": voice + "_asr",
            "asrSceneCode": "asr", "asrDeploymentCode": self.deployment, "mode": "realtime",
            "audio": audio_format(20, 160, skip)})
        sent = 0
        credit = 0
        asr_ready = finish_sent = chat_sent = ready = tail = False
        received = valid = consumed = trim_end = 0
        pre_skip = remaining_skip = 0
        transcript = ""
        next_upload = time.monotonic()
        deadline = time.monotonic() + 110
        next_report = time.monotonic() + 1
        down_bytes = down_packets = 0
        audio_since_report = 0
        decoder = self.opus.decoder()
        try:
            while time.monotonic() < deadline:
                now = time.monotonic()
                if now >= next_report:
                    print(f"AI_AUDIO voice={voice} rx_opus_bytes_per_sec={audio_since_report} total_bytes={down_bytes} packets={down_packets}", flush=True)
                    next_report = now + 1
                    audio_since_report = 0
                if asr_ready and sent < len(packets) and now >= next_upload and (sent + 1) * 320 <= credit:
                    last = sent + 1 == len(packets)
                    await self.bridge.send(pack_audio(voice, [packets[sent]], last=last, trim=trim if last else 0))
                    sent += 1
                    next_upload = now + 0.02
                if asr_ready and sent == len(packets) and not finish_sent:
                    await self.bridge.control("asr_finish", {"voiceId": voice, "streamId": voice + "_asr",
                        "totalFrames": sent * 320, "validFrames": sent * 320 - skip - trim})
                    finish_sent = True
                try:
                    event = await self.bridge.recv(0.01)
                except asyncio.TimeoutError:
                    continue
                if isinstance(event, bytes):
                    ident, payloads, last, packet_trim = unpack_audio(event)
                    if ident != voice:
                        assert ident in self.cancelled, "unknown stale stream"
                        self.stale += 1
                        continue
                    assert ready and not tail
                    assert received + len(payloads) * 960 <= consumed + 15360
                    for packet in payloads:
                        self.opus.decode(decoder, packet, 960)
                        down_bytes += len(packet); audio_since_report += len(packet); down_packets += 1
                        head = min(remaining_skip, 960); remaining_skip -= head
                        valid += 960 - head
                        received += 960
                    if last:
                        trim_end = packet_trim
                        valid -= trim_end
                        tail = True
                    consumed = received
                    await self.bridge.control("audio_flow", {"voiceId": voice, "streamId": stream,
                        "consumedFrames": consumed, "maxSendFrames": consumed + 15360})
                    if interrupt and down_packets >= 3:
                        if len(self.cancelled) == 8:
                            self.cancelled.pop(next(iter(self.cancelled)))
                        self.cancelled[voice] = True
                        await self.bridge.control("voice_cancel", {"voiceId": voice, "streamId": stream, "reason": "user_interrupt"})
                        print(f"AI_INTERRUPT voice={voice} packets={down_packets}; start new ASR without waiting for ACK", flush=True)
                        return {"voice": voice, "cancelled": True, "packets": down_packets}
                    continue
                kind, p = event.get("type"), event.get("payload", {})
                if kind in ("_closed", "_eof"):
                    raise RuntimeError(f"WS ended before turn terminal: {event}")
                if kind == "ping":
                    await self.bridge.control("pong")
                    continue
                if kind == "pong":
                    continue
                ident = p.get("voiceId")
                if kind == "voice_cancelled":
                    assert ident in self.cancelled and p.get("streamId") == ident + "_audio"
                    assert p.get("cancelled") is True and p.get("noMoreFrames") is True
                    if ident not in self.cancel_acks:
                        self.cancel_acks.add(ident)
                        print("AI_CANCEL_ACK", ident, flush=True)
                    continue
                if ident and ident != voice:
                    assert ident in self.cancelled, "unrelated voiceId"
                    self.stale += 1
                    continue
                if kind in ("error", "asr_error", "tts_error"):
                    raise RuntimeError("AI backend error " + json.dumps({k: p.get(k) for k in ("code", "message", "request_id")}, ensure_ascii=False))
                if kind in ("asr_partial", "asr_final", "chat_delta", "chat_final", "chat_done", "tts_sentence_start"):
                    text = p.get("text", p.get("delta", ""))
                    if text:
                        print("AI_TEXT", kind, voice, text, flush=True)
                if kind == "asr_ready":
                    assert not asr_ready and p.get("streamId") == voice + "_asr"
                    assert p.get("audio") == audio_format(20, 160, skip), p
                    assert p.get("audioFlow") == {"capacityFrames": 32000, "consumedFrames": 0, "maxSendFrames": 16000}, p
                    credit = 16000; asr_ready = True
                elif kind == "audio_flow" and p.get("streamId") == voice + "_asr":
                    limit = p.get("maxSendFrames"); used = p.get("consumedFrames")
                    assert type(limit) is int and type(used) is int and limit >= credit and 0 <= used <= sent * 320
                    assert used <= limit <= used + 32000 and used % 320 == limit % 320 == 0
                    credit = limit
                elif kind == "asr_final":
                    text = p.get("text", "")
                    if text:
                        transcript = text if text.startswith(transcript) else transcript + text
                    if p.get("isLast", True) and not chat_sent:
                        assert finish_sent and transcript, "ASR did not recognize synthetic speech"
                        await self.bridge.control("asr_close", {"voiceId": voice})
                        request = {"voiceId": voice, "streamId": stream, "text": transcript,
                            "audio": audio_format(60, 512), "audioFlow": {"capacityFrames": 31680, "consumedFrames": 0, "maxSendFrames": 15360},
                            "requestOptions": json.dumps({"variables": {"product_name": self.product}}, ensure_ascii=False)}
                        if self.conversation:
                            request["conversationId"] = self.conversation
                        await self.bridge.control("voice_chat", request)
                        chat_sent = True
                elif kind == "tts_ready":
                    assert chat_sent and not ready and p.get("streamId") == stream
                    audio = p.get("audio", {})
                    pre_skip = audio.get("preSkipSamples")
                    assert type(pre_skip) is int and 1 <= pre_skip <= 319
                    assert audio == audio_format(60, 512, pre_skip), p
                    assert p.get("audioFlow") == {"capacityFrames": 31680, "consumedFrames": 0, "maxSendFrames": 15360}, p
                    remaining_skip = pre_skip; ready = True
                    if p.get("conversationId"):
                        self.conversation = p["conversationId"]
                elif kind == "tts_final":
                    assert ready and tail and p.get("streamId") == stream
                    assert p.get("totalFrames") == received and p.get("validFrames") == valid and p.get("noMoreFrames") is True, p
                    assert received - pre_skip - trim_end == valid
                    await self.bridge.control("tts_close", {"voiceId": voice})
                    print(f"AI_TURN_OK voice={voice} total_bytes={down_bytes} packets={down_packets} frames={received} valid={valid}", flush=True)
                    return {"voice": voice, "cancelled": False, "packets": down_packets}
            raise TimeoutError("AI turn did not reach terminal within 110s")
        finally:
            self.opus.lib.opus_decoder_destroy(decoder)


def synthetic_speech(output, espeak, espeak_data=None, voice="en-us"):
    output.mkdir(parents=True, exist_ok=True)
    texts = ["Please answer in one short sentence. What is one plus one?",
             "Stop the previous answer. In one short sentence, say what color the sky is."]
    waves = []
    for i, text in enumerate(texts):
        raw, path = output / f"speech-{i}-source.wav", output / f"speech-{i}.wav"
        command = [str(espeak)] + (["--path=" + str(espeak_data)] if espeak_data else [])
        subprocess.run(command + ["-v", voice, "-s", "155", "-w", str(raw), text], check=True, capture_output=True)
        subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-i", str(raw),
                        "-ar", "16000", "-ac", "1", "-c:a", "pcm_s16le", "-y", str(path)], check=True)
        with wave.open(str(path)) as source:
            assert source.getnchannels() == 1 and source.getframerate() == 16000 and source.getsampwidth() == 2
            waves.append(source.readframes(source.getnframes()))
    return waves


def ticket(config_path):
    config = configparser.ConfigParser(interpolation=None)
    assert config.read(config_path), "cannot read AI credentials"
    ai = config["ai"]
    base = ai["api_base"].rstrip("/")
    assert base.startswith("https://")
    request = urllib.request.Request(base + "/device/ai/ticket", method="POST",
        headers={"Content-Type": "application/json"}, data=json.dumps({"client_id": ai["client_id"], "client_secret": ai["client_secret"]}).encode())
    with urllib.request.urlopen(request, timeout=20) as response:
        result = json.load(response)
    assert result.get("code") == "ok", "ticket rejected"
    data = result["data"]
    assert data["sn"] == ai["sn"] and 60 < data["expires_in"] <= 86400
    print("AI_TICKET_OK (credential/token not logged)", flush=True)
    return "wss://" + base[8:] + "/device/ai/ws", data["device_token"], ai.get("product_name", "智能玩具"), ai.get("asr_deployment", "asr-ecloud-realtime")


async def live(args):
    pcm = synthetic_speech(Path(args.output), Path(args.espeak), args.espeak_data, args.voice)
    opus = Opus()
    encoded = [opus.encode(item) for item in pcm]
    url, token, product, deployment = await asyncio.to_thread(ticket, args.credentials)
    for session in range(args.sessions):
        bridge = await Bridge.connect(args.binary, url, token, args.ca)
        try:
            conversation = Conversation(bridge, opus, product, deployment)
            await conversation.turn(*encoded[0])
            cancelled = await conversation.turn(*encoded[0], interrupt=True)
            await conversation.turn(*encoded[1])
            assert cancelled["voice"] in conversation.cancel_acks, "cancel ACK not confirmed"
            print("AI_SESSION_OK index=", session + 1, "normal + interrupt + new speech; stale_old_events=", conversation.stale, flush=True)
        finally:
            await bridge.close()
        print("AI_WS_CLOSED cleanly; next session creates a new connection", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True)
    parser.add_argument("--credentials", required=True)
    parser.add_argument("--espeak", required=True)
    parser.add_argument("--espeak-data")
    parser.add_argument("--voice", default="en-us")
    parser.add_argument("--ca", help="explicit trusted CA bundle; default uses system CA store")
    parser.add_argument("--sessions", type=int, default=1)
    parser.add_argument("--output", default="artifacts/ai-voice")
    args = parser.parse_args()
    if not 1 <= args.sessions <= 5:
        parser.error("sessions must be 1..5; live runs consume the test account's AI quota")
    asyncio.run(live(args))


if __name__ == "__main__":
    main()
