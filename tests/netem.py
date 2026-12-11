#!/usr/bin/env python3
"""Explicit privileged integration test, modifies only a new network namespace.
Usage: sudo python3 tests/netem.py build/reliability_tests
Not part of normal CTest; no host qdisc, routes or firewall are modified.
"""
import os
import selectors
import subprocess
import sys
import uuid
import time
from pathlib import Path


def run(binary):
    if os.geteuid() != 0:
        raise SystemExit('netem requires root/CAP_NET_ADMIN; run explicitly via sudo')
    namespace = 'litewebrtc-' + uuid.uuid4().hex[:12]
    def ip(*args):
        subprocess.run(['ip', *args], check=True, capture_output=True)
    def netem(*args):
        ip('netns', 'exec', namespace, 'tc', 'qdisc', 'replace', 'dev', 'lo', 'root', 'netem', *args)
    ip('netns', 'add', namespace)
    try:
        ip('-n', namespace, 'link', 'set', 'lo', 'up')
        for name, args in [
            ('delay-loss-reorder-rate', ['delay', '12ms', '4ms', 'loss', '2%', 'reorder', '10%', '50%', 'rate', '2mbit', 'limit', '128']),
            ('blackhole-recovery', ['loss', '100%', 'limit', '16']),
            ('consent-expiry', ['loss', '100%', 'limit', '16']),
        ]:
            netem('delay', '1ms', 'limit', '128')
            proc = subprocess.Popen(['ip', 'netns', 'exec', namespace, binary, '--consent' if name == 'consent-expiry' else '--network'],
                                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            try:
                selector = selectors.DefaultSelector(); selector.register(proc.stdout, selectors.EVENT_READ)
                deadline = time.monotonic() + 20
                while True:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0 or not selector.select(remaining):
                        raise AssertionError('connection setup timed out')
                    line = proc.stdout.readline().strip()
                    if line == 'READY': break
                    if 'FAIL' in line: raise AssertionError(line)
                selector.close()
                netem(*args)
                proc.stdin.write('\n'); proc.stdin.flush()
                if name == 'blackhole-recovery':
                    # Bounded wait for the deliberately isolated outage only.
                    time.sleep(.7)
                    netem('delay', '5ms', 'loss', '1%', 'rate', '2mbit', 'limit', '128')
                out, err = proc.communicate(timeout=65)
                assert proc.returncode == 0, (name, proc.returncode, out, err)
                print('PASS netem', name, out.strip(), flush=True)
            finally:
                if proc.poll() is None: proc.kill(); proc.communicate()
    finally:
        ip('netns', 'del', namespace)


if __name__ == '__main__': run(str(Path(sys.argv[1]).resolve()))
