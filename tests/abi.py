#!/usr/bin/env python3
"""Check public 0.4 config ABI and exact shared exports using installed headers.
Usage: python3 tests/abi.py <stage-directory> [baseline-git-ref]
No credential, real network service, phone or codec process is used.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def run(*args):
    return subprocess.check_output(args, text=True)


stage = Path(sys.argv[1]).resolve()
baseline = sys.argv[2] if len(sys.argv) > 2 else '66ee128'
headers = stage / 'include/litewebrtc'
current = (headers / 'litewebrtc_p2p.h').read_text()
old = run('git', 'show', f'{baseline}:include/litewebrtc_p2p.h')


def config(text):
    end = text.index('} litewebrtc_p2p_config;')
    start = text.rfind('typedef struct {', 0, end)
    return text[start:end + len('} litewebrtc_p2p_config;')]


assert config(old) == config(current), 'public config layout changed'
libdir = stage / 'lib'
if not libdir.exists():
    libdir = stage / 'lib64'
dso = libdir / 'liblitewebrtc.so'
expected = set()
for header in headers.glob('*.h'):
    expected.update(re.findall(r'\b(litewebrtc_[a-z0-9_]+)\s*\(', header.read_text()))
if dso.exists():
    exported = {line.split()[-1] for line in run('nm', '-D', '--defined-only', str(dso)).splitlines()}
    assert exported == expected, (sorted(expected - exported), sorted(exported - expected))
    dynamic = run('readelf', '-d', str(dso))
    assert 'Library soname: [liblitewebrtc.so.0.4]' in dynamic
    print('PASS exact DSO exports:', len(exported), 'SONAME=liblitewebrtc.so.0.4')
with tempfile.TemporaryDirectory(prefix='litewebrtc-abi-') as work:
    work = Path(work)
    (work / 'old.h').write_text(old)
    body = '#include "{header}"\n#include <stdio.h>\nint main(void){{printf("%zu\\n",sizeof(litewebrtc_p2p_config));return 0;}}\n'
    sizes = []
    for name, header in [('old', str(work / 'old.h')), ('new', str(headers / 'litewebrtc_p2p.h'))]:
        source = work / (name + '.c')
        source.write_text(body.format(header=header))
        exe = work / name
        subprocess.run(['cc', str(source), '-o', str(exe)], check=True)
        sizes.append(int(run(str(exe)).strip()))
    assert sizes[0] == sizes[1]
    print('PASS config declaration unchanged, sizeof=', sizes[0])
    source = work / 'consumer.c'
    includes = ''.join(f'#include <litewebrtc/{h.name}>\n' for h in headers.glob('*.h'))
    source.write_text(includes + 'int main(void){litewebrtc_p2p_config c;litewebrtc_p2p_config_init(&c);return c.mtu==1200?0:1;}\n')
    for kind in ['static', 'shared'] if dso.exists() else ['static']:
        exe = work / ('consumer-' + kind)
        link = [str(libdir / 'liblitewebrtc.a')] if kind == 'static' else ['-L'+str(libdir), '-Wl,-rpath,'+str(libdir), '-llitewebrtc']
        subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-I'+str(stage / 'include'), str(source), *link, '-pthread', '-lm', '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        print('PASS installed', kind, 'consumer (all installed headers)')
