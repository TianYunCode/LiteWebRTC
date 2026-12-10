"""Test-only aiortc extension: independent RFC 7798 payload decoding via PyAV.

Stock aiortc 1.14 has no H265 codec. This adapter changes only test-process codec
registration/receive depayload, not LiteWebRTC, installed files or SRTP/DTLS/ICE.
Outbound call video is explicitly kept H264 to model the native App's asymmetry.
"""
import av
from copy import deepcopy
from fractions import Fraction


def enable():
    import aiortc.codecs as codecs
    import aiortc.rtcrtpreceiver as receiver
    from aiortc.rtcrtpparameters import RTCRtpCodecParameters
    # Match the App-facing wire profile in the device source, including PTs.
    h264 = deepcopy(next(c for c in codecs.CODECS["video"] if c.mimeType.lower() == "video/h264"
                         and c.parameters.get("profile-level-id") == "42e01f"))
    h264.payloadType = 104
    codecs.CODECS["video"] = [h264, RTCRtpCodecParameters(
        mimeType="video/H265", clockRate=90000, payloadType=105,
        parameters={"profile-id": "1", "level-id": "0"})]
    for codec in codecs.CODECS["audio"]:
        if codec.mimeType == "audio/opus":
            codec.payloadType = 111
    old_depayload, old_decoder = receiver.depayload, receiver.get_decoder

    def depayload(codec, data):
        if codec.mimeType.lower() != "video/h265":
            return old_depayload(codec, data)
        if len(data) < 2:
            raise ValueError("short H265 header")
        kind = (data[0] >> 1) & 63
        if kind < 48:
            return b"\x00\x00\x00\x01" + data
        if kind == 49 and len(data) >= 4:
            start, unit = data[2] & 128, data[2] & 63
            prefix = b"\x00\x00\x00\x01" + bytes([(data[0] & 0x81) | (unit << 1), data[1]]) if start else b""
            return prefix + data[3:]
        if kind == 48:
            pos, out = 2, b""
            while pos < len(data):
                if pos + 2 > len(data):
                    raise ValueError("short AP")
                size = int.from_bytes(data[pos:pos+2], "big")
                pos += 2
                if size < 2 or pos + size > len(data):
                    raise ValueError("invalid AP length")
                out += b"\x00\x00\x00\x01" + data[pos:pos+size]
                pos += size
            return out
        raise ValueError("unsupported H265 payload")

    class Decoder:
        def __init__(self):
            self.decoder = av.CodecContext.create("hevc", "r")
            self.decoder.thread_count = 1

        def decode(self, encoded):
            packet = av.Packet(encoded.data)
            packet.pts = encoded.timestamp
            packet.time_base = Fraction(1, 90000)
            try:
                return self.decoder.decode(packet)
            except av.FFmpegError:
                return []

    receiver.depayload = depayload
    receiver.get_decoder = lambda codec: Decoder() if codec.mimeType.lower() == "video/h265" else old_decoder(codec)
