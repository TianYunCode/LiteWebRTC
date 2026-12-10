#!/usr/bin/env python3
"""Loopback RFC 6455 AI/Opus regression. No backend, credentials or Python packages."""
import asyncio
import base64
import ctypes.util
import hashlib
import json
import ssl
import subprocess
import tempfile
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'sim'))
from ai_voice_test import Bridge, Conversation, Opus, audio_format, pack_audio, unpack_audio

GUID = b'258EAFA5-E914-47DA-95CA-C5AB0DC85B11'


async def receive(reader):
    a, b = await reader.readexactly(2)
    assert a & 0xf0 == 0x80 and b & 0x80
    length = b & 127
    if length == 126:
        length = int.from_bytes(await reader.readexactly(2), 'big')
    elif length == 127:
        length = int.from_bytes(await reader.readexactly(8), 'big')
    assert length <= 8192
    mask = await reader.readexactly(4)
    data = await reader.readexactly(length)
    return a & 15, bytes(value ^ mask[i % 4] for i, value in enumerate(data))


async def send(writer, opcode, data):
    n = len(data)
    length = bytes([n]) if n < 126 else b'\x7e' + struct.pack('!H', n)
    writer.write(bytes([0x80 | opcode]) + length + data)
    await writer.drain()


async def control(writer, kind, **payload):
    await send(writer, 1, json.dumps({'type': kind, 'payload': payload}, ensure_ascii=False).encode())


async def serve(reader, writer, opus, samples, tts_skip, results, drop=False):
    decoder = None
    try:
        request = await reader.readuntil(b'\r\n\r\n')
        assert request.startswith(b'GET /device/ai/ws ')
        headers = dict(line.split(b': ', 1) for line in request.split(b'\r\n')[1:-2])
        signature = base64.b64encode(hashlib.sha1(headers[b'Sec-WebSocket-Key'] + GUID).digest())
        writer.write(b'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                     b'Sec-WebSocket-Accept: ' + signature + b'\r\n\r\n')
        await writer.drain()
        if drop:
            # Let the C client report OPEN, then drop TCP without a WS Close.
            await asyncio.sleep(0.15)
            results.put_nowait('dropped')
            return
        num = 0
        old = None
        completed = stops = 0
        flow = {'capacityFrames': 31680, 'consumedFrames': 0, 'maxSendFrames': 15360}
        while True:
            opcode, raw = await receive(reader)
            if opcode == 8:
                await send(writer, 8, raw)
                assert num == 3 and completed == 2 and stops == 1
                results.put_nowait('ok')
                return
            if opcode == 2:
                ident, packets, last, trim = unpack_audio(raw, down=False)
                assert ident == voice and not tail and decoder
                for packet in packets:
                    opus.decode(decoder, packet, 320)
                uploaded += 320 * len(packets)
                tail = last
                if uploaded % 1600 == 0:
                    await control(writer, 'audio_flow', voiceId=voice, streamId=voice + '_asr',
                                  consumedFrames=uploaded, maxSendFrames=uploaded + 16000)
                continue
            assert opcode == 1
            event = json.loads(raw)
            kind, p = event['type'], event['payload']
            if kind == 'asr_open':
                num += 1
                voice = p['voiceId']; uploaded = 0; tail = False
                assert p['audio'] == audio_format(20, 160, p['audio']['preSkipSamples'])
                skip = p['audio']['preSkipSamples']
                assert p['streamId'] == voice + '_asr'
                decoder = opus.decoder()
                if old:
                    # Old stream audio/text and duplicate ACK arriving during new ASR.
                    await send(writer, 2, pack_audio(old, samples[:1], down=True))
                    await control(writer, 'chat_delta', voiceId=old, delta='THIS MUST NOT REACH ACTIVE TURN')
                    for _ in range(2):
                        await control(writer, 'voice_cancelled', voiceId=old, streamId=old+'_audio',
                                      cancelled=True, noMoreFrames=True, reason='user_interrupt')
                await control(writer, 'asr_ready', voiceId=voice, streamId=voice+'_asr', audio=p['audio'],
                              audioFlow={'capacityFrames': 32000, 'consumedFrames': 0, 'maxSendFrames': 16000})
            elif kind == 'asr_finish':
                assert tail and p['totalFrames'] == uploaded and p['validFrames'] == uploaded - skip - trim
                opus.lib.opus_decoder_destroy(decoder); decoder = None
                await control(writer, 'asr_final', voiceId=voice, text=f'合成输入第 {num} 轮', isLast=True)
            elif kind == 'asr_close':
                assert p['voiceId'] == voice
            elif kind == 'voice_chat':
                assert p['text'] == f'合成输入第 {num} 轮' and p['audioFlow'] == flow
                if num > 1:
                    assert p['conversationId'] == 'loopback-context'
                stream = voice + '_audio'
                await control(writer, 'tts_ready', voiceId=voice, streamId=stream,
                              audio=audio_format(60, 512, tts_skip), audioFlow=flow, conversationId='loopback-context')
                await control(writer, 'chat_delta', voiceId=voice, delta=f'第 {num} 轮测试回复')
                if num == 2:
                    await send(writer, 2, pack_audio(voice, samples[:2], down=True))
                    await send(writer, 2, pack_audio(voice, samples[2:3], down=True))
                else:
                    await send(writer, 2, pack_audio(voice, samples[:2], down=True))
                    await asyncio.sleep(1.05)  # one nonzero one-second audio report
                    await send(writer, 2, pack_audio(voice, samples[2:4], down=True, last=True, trim=16))
                    await control(writer, 'tts_final', voiceId=voice, streamId=stream,
                                  totalFrames=3840, validFrames=3840-tts_skip-16, noMoreFrames=True)
            elif kind == 'voice_cancel':
                assert num == 2 and p == {'voiceId': voice, 'streamId': voice+'_audio', 'reason': 'user_interrupt'}
                old = voice; stops += 1
            elif kind == 'audio_flow':
                assert p['voiceId'] == voice and p['maxSendFrames'] - p['consumedFrames'] == 15360
            elif kind == 'tts_close':
                assert num in (1, 3) and p['voiceId'] == voice
                completed += 1
            else:
                raise AssertionError(kind)
    except BaseException as exc:
        results.put_nowait(exc)
    finally:
        if decoder:
            opus.lib.opus_decoder_destroy(decoder)
        writer.close()
        await writer.wait_closed()


async def scenario(binary, tls=None, ca=None):
    opus = Opus()
    pcm = bytes(320 * 60 * 2)  # 1.2s to exercise uplink credit renewal
    encoded = opus.encode(pcm)
    samples, skip, _ = opus.encode(bytes(960 * 4 * 2), samples=960, maximum=512)
    results = asyncio.Queue()
    counter = 0
    def connection(reader, writer):
        nonlocal counter
        counter += 1
        return serve(reader, writer, opus, samples, skip, results, drop=tls is None and counter == 1)
    async with await asyncio.start_server(connection, '127.0.0.1', 0, ssl=tls) as server:
        url = f"{'wss' if tls else 'ws'}://localhost:{server.sockets[0].getsockname()[1]}/device/ai/ws"
        if not tls:
            bad = await Bridge.connect(binary, url)
            terminal = await bad.recv(3)
            assert terminal == {'type': '_closed', 'reason': -10}, terminal
            await bad.close(expected_exit=1)
            assert await results.get() == 'dropped'
        for _ in range(1 if tls else 2):
            bridge = await Bridge.connect(binary, url, ca=ca)
            try:
                c = Conversation(bridge, opus)
                assert (await c.turn(*encoded))['packets'] == 4
                cancelled = await c.turn(*encoded, interrupt=True)
                assert cancelled['packets'] == 3
                assert (await c.turn(*encoded))['packets'] == 4
                assert c.stale == 2 and cancelled['voice'] in c.cancel_acks
            finally:
                await bridge.close()
            assert await asyncio.wait_for(results.get(), 2) == 'ok'


async def main(binary):
    await scenario(binary)
    with tempfile.TemporaryDirectory() as folder:
        cert, key = Path(folder)/'ca.pem', Path(folder)/'key.pem'
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256',
                        '-nodes', '-keyout', str(key), '-out', str(cert), '-days', '1', '-subj', '/CN=localhost',
                        '-addext', 'subjectAltName=DNS:localhost'], check=True, capture_output=True)
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.minimum_version = tls.maximum_version = ssl.TLSVersion.TLSv1_2
        tls.load_cert_chain(cert, key)
        await scenario(binary, tls, cert)
    print('PASS AI WS/WSS voice / credit / cancel-then-ASR / stale isolation / abrupt-close recovery / reconnect')


if __name__ == '__main__':
    if not ctypes.util.find_library('opus'):
        print('SKIP: libopus runtime missing')
        raise SystemExit(77)
    asyncio.run(main(sys.argv[1]))
