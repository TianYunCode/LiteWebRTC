#!/usr/bin/env python3
"""Run explicit local rebuild/resource workload. No external services.
Usage: python3 tests/resources.py <recovery_tests> [cycles=100]
One process per workload; child reports Linux getrusage peak RSS and CPU.
For target-board results cross-compile the C workload with tests enabled and
run it on the board. Host RSS is not a substitute for embedded memory usage.
"""
import subprocess
import sys
from pathlib import Path

binary = Path(sys.argv[1]).resolve()
cycles = int(sys.argv[2]) if len(sys.argv) > 2 else 100
if not 1 <= cycles <= 10000:
    raise SystemExit('cycles must be 1..10000')
subprocess.run([str(binary), str(cycles)], check=True, timeout=cycles * 20 + 30)
