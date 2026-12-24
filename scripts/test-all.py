#!/usr/bin/env python3
"""Runs every local test suite in parallel.

The receiver listens on fixed ports (45110, 45111, DLNA, mDNS), so suites used
to run one after another. Here each job gets its own Linux network namespace
(unshare -rn): its own 127.0.0.1 and ports, no root needed. The browser GUI
suite is also split into shards, one receiver and browser each.

  python3 scripts/test-all.py            # build, then all tests
  python3 scripts/test-all.py --nacl     # also build and check the ARM receiver
  JOBS=8 python3 scripts/test-all.py     # fewer parallel jobs (default: all cores)
"""
import concurrent.futures
import os
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TESTS = ROOT / 'tests'
BUILD = ROOT / 'native/build'
JOBS = int(os.environ.get('JOBS') or os.cpu_count() or 4)
PY = sys.executable
# Loopback plus a dummy interface with a multicast route: the receiver's mDNS needs one.
NAMESPACE = '''ip link set lo up
ip link add d0 type dummy 2>/dev/null || ip link add d0 type veth peer name d1
ip addr add 10.77.0.1/24 dev d0 && ip link set d0 multicast on up && ip route add 224.0.0.0/4 dev d0
ip link set d1 up 2>/dev/null
exec "$@"'''


def isolated(command):
    return ['unshare', '-rn', 'sh', '-c', NAMESPACE, 'namespace'] + command


def namespaces_work():
    try:
        return subprocess.run(isolated(['true']), capture_output=True, timeout=10).returncode == 0
    except (OSError, subprocess.TimeoutExpired):
        return False


def run(name, command, cwd, wrap):
    start = time.time()
    try:
        done = subprocess.run(wrap(command), cwd=cwd, capture_output=True, text=True, timeout=900)
        code, output = done.returncode, done.stdout + done.stderr
    except subprocess.TimeoutExpired as error:
        code, output = -1, 'timed out after 900 s\n' + (error.stdout or b'').decode(errors='replace')[-4000:]
    return name, code, output, time.time() - start


def gui_shards(count):
    names = re.findall(r'^    def (test_\w+)', (TESTS / 'test_gui.py').read_text(), re.M)
    shards = [names[i::count] for i in range(count)]
    return [('test_gui[%d/%d]' % (i + 1, count), [PY, '-m', 'unittest'] + ['test_gui.GUI.' + n for n in shard], TESTS)
            for i, shard in enumerate(shards) if shard]


def main():
    nacl = '--nacl' in sys.argv[1:]
    began = time.time()
    print('Building the host receiver (%d jobs)…' % JOBS, flush=True)
    if not (BUILD / 'CMakeCache.txt').exists():
        subprocess.run(['bash', str(ROOT / 'scripts/build-local.sh')], check=True, env=dict(os.environ, JOBS=str(JOBS)))
    else:
        subprocess.run(['cmake', '--build', str(BUILD), '-j%d' % JOBS], check=True, stdout=subprocess.DEVNULL)
    parallel = namespaces_work()
    if not parallel:
        print('Network namespaces unavailable (unshare -rn): running the suites one after another.', flush=True)
    wrap = isolated if parallel else (lambda command: command)

    listing = subprocess.run(['ctest', '--test-dir', str(BUILD), '-N'], capture_output=True, text=True, check=True).stdout
    native = re.findall(r'Test +#\d+: (\S+)', listing)
    jobs = gui_shards(max(1, min(8, JOBS // 2)) if parallel else 1)
    jobs += [(m, [PY, '-m', 'unittest', m], TESTS) for m in ('test_mirror_gui', 'test_share_gui', 'test_photo_gui', 'test_direct_video_gui')]
    # Slowest native tests first, so they do not finish last.
    native.sort(key=lambda n: n not in ('govee_album_lights', 'wled_album_lights', 'snapcast_client'))
    jobs += [(n, ['ctest', '--test-dir', str(BUILD), '-R', '^%s$' % re.escape(n), '--output-on-failure'], ROOT) for n in native]
    jobs.append(('test_release', [PY, str(TESTS / 'test_release.py')], ROOT))
    if nacl:
        nexe = Path(os.environ.get('AIRTIZEN_DEPS_DIR', ROOT.parent / '.airtizen-deps')) / 'receiver-nacl-build/airtizen_receiver.nexe'
        jobs.insert(0, ('nacl_receiver', ['sh', '-c', 'JOBS=%d ./scripts/build-nacl-receiver.sh && "%s" tests/test_embedded_package.py "%s"' % (JOBS, PY, nexe)], ROOT))

    failed = []
    with concurrent.futures.ThreadPoolExecutor(JOBS if parallel else 1) as pool:
        # The NaCl build is not a receiver: it needs no namespace.
        futures = [pool.submit(run, name, command, cwd, (lambda c: c) if name == 'nacl_receiver' else wrap) for name, command, cwd in jobs]
        for future in concurrent.futures.as_completed(futures):
            name, code, output, seconds = future.result()
            print('%s %-32s %6.1f s' % ('ok  ' if code == 0 else 'FAIL', name, seconds), flush=True)
            if code:
                failed.append(name)
                print(output[-6000:], flush=True)
    print('%d jobs, %d failed, %.1f s in all' % (len(jobs), len(failed), time.time() - began))
    if failed:
        print('Failed: ' + ', '.join(failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
