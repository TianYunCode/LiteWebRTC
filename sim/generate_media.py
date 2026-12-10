#!/usr/bin/env python3
"""Maintenance-only synthetic media generator. No camera, mic, or codec runtime
dependency in the C simulator. All-intra frames can repeat at arbitrary RTP time.
"""
import hashlib
import json
import subprocess
from pathlib import Path


def main():
    root = Path(__file__).resolve().parent
    root.joinpath('generated').mkdir(exist_ok=True)
    for codec, encoder in [('h264', 'libx264'), ('h265', 'libx265')]:
        path = root / 'generated' / ('frame.' + codec)
        command = ['ffmpeg', '-hide_banner', '-loglevel', 'error', '-f', 'lavfi', '-i',
                   'testsrc2=size=320x240:rate=10', '-frames:v', '30', '-pix_fmt', 'yuv420p',
                   '-c:v', encoder, '-preset', 'ultrafast']
        if codec == 'h264':
            command += ['-tune', 'zerolatency', '-profile:v', 'baseline', '-x264-params', 'keyint=1:repeat-headers=1']
        else:
            command += ['-x265-params', 'keyint=1:repeat-headers=1:pools=1:frame-threads=1:log-level=error']
        command += ['-f', 'h264' if codec == 'h264' else 'hevc', '-y', str(path)]
        subprocess.run(command, check=True)
        data = path.read_bytes()
        probe = json.loads(subprocess.check_output([
            'ffprobe', '-v', 'error', '-show_packets', '-show_entries', 'packet=pos,size',
            '-of', 'json', str(path)]))
        frames = [(int(p['pos']), int(p['size'])) for p in probe['packets']]
        assert len(frames) == 30 and frames[0][0] == 0
        assert sum(n for _, n in frames) == len(data)
        assert all(at + n == frames[i + 1][0] for i, (at, n) in enumerate(frames[:-1]))
        assert len({hashlib.sha256(data[at:at+n]).digest() for at, n in frames}) == 30
        lines = [f'/* 30 distinct synthetic access units, 10fps/3s loop, FFmpeg {encoder}. */',
                 f'static const unsigned char sim_{codec}_data[] = {{']
        lines += ['  ' + ','.join(f'0x{x:02x}' for x in data[i:i+16]) + ',' for i in range(0, len(data), 16)]
        lines += ['};', f'static const struct {{ unsigned offset, size; }} sim_{codec}_frames[] = {{']
        lines.extend(f'  {{{at},{n}}},' for at, n in frames)
        lines += ['};', '']
        (root / ('media_' + codec + '.h')).write_text('\n'.join(lines))
        print(codec, len(data), len(frames), 'distinct frames')
    path = root / 'generated' / 'tone.opus'
    subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-f', 'lavfi', '-i',
                    'sine=frequency=440:sample_rate=48000:duration=1', '-ac', '1', '-c:a', 'libopus',
                    '-b:a', '24000', '-frame_duration', '20', '-f', 'opus', '-y', str(path)], check=True)
    # Ogg lacing is parsed here only; the simulator holds raw 20ms Opus packets.
    data = path.read_bytes(); pos = 0; pending = bytearray(); packets = []
    while pos < len(data):
        assert data[pos:pos+4] == b'OggS'
        count = data[pos+26]; laces = data[pos+27:pos+27+count]; body = pos+27+count
        for length in laces:
            pending += data[body:body+length]; body += length
            if length < 255:
                packets.append(bytes(pending)); pending.clear()
        pos = body
    packets = packets[2:52]  # exclude OpusHead/Tags; 1s loop
    lines = ['/* Synthetic 440Hz 20ms raw Opus packets, 48kHz mono. */']
    for i, packet in enumerate(packets):
        lines.append(f'static const unsigned char sim_opus_{i}[] = {{' + ','.join(f'0x{x:02x}' for x in packet) + '};')
    lines.append('static const struct { const unsigned char *data; unsigned size; } sim_opus[] = {')
    lines.extend(f'  {{sim_opus_{i},sizeof(sim_opus_{i})}},' for i in range(len(packets)))
    lines += ['};', '']
    (root / 'media_opus.h').write_text('\n'.join(lines))
    print('opus', len(packets), 'packets')


if __name__ == '__main__':
    main()
