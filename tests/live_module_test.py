"""Rebuild real code under one running SDK client, including a failed edit."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time


def exercise(prefix, sample, root, changes):
    source = shutil.copytree(sample, root / 'editable')
    logic = source / 'logic.c'
    original = logic.read_bytes()
    log = root / 'session.log'
    env = dict(os.environ, TEMP=str(root), TMP=str(root), TMPDIR=str(root))

    def save(contents):
        pending = source / 'pending.c'
        pending.write_bytes(contents)
        start = time.monotonic()
        pending.replace(logic)
        return start

    with log.open('wb') as output:
        watcher = subprocess.Popen(
            [sys.executable, '-u', str(source / 'watch.py'), '--prefix', str(prefix)],
            cwd=root, env=env, stdout=output, stderr=subprocess.STDOUT)

    def expect(pattern):
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            text = log.read_text(encoding='utf-8', errors='replace')
            match = re.search(pattern, text)
            if match:
                return match.groups()
            if watcher.poll() is not None:
                break
            time.sleep(0.01)
        raise RuntimeError(f'Missing {pattern}\n{text[-4000:]}')

    try:
        expect(r'active=1 ticks=0 position=0 ')
        marker, = root.glob('laiue-live-*/run/generation.txt')
        # A compiler error must leave the running application ticking.
        save(b'#error intentional broken edit\n')
        expect(r'Generation 2 skipped:[^\n]*\n[\s\S]*running=1 ticks=(\d+)')
        if marker.read_bytes() != b'1\n':
            raise RuntimeError('Published a failed build')

        ticks = position = 0
        step = 1
        for generation in range(3, changes + 3):
            new_step = -2 if generation % 2 else 3
            edit = original.replace(b'#define LAIUE_DEMO_STEP 1',
                                    f'#define LAIUE_DEMO_STEP {new_step}'.encode('ascii'))
            start = save(edit)
            values = expect(rf'active={generation} ticks=(\d+) position=(-?\d+) '
                            r'load_us=([\d.]+) commit_us=([\d.]+) main_us=([\d.]+)')
            elapsed = (time.monotonic() - start) * 1000
            now, where = map(int, values[:2])
            if now <= ticks or where != position + (now - ticks) * step:
                raise RuntimeError(f'State changed across replacement {generation}')
            print(f'build={generation} edit_ms={elapsed:.2f} load_us={values[2]} '
                  f'commit_us={values[3]} main_us={values[4]} ticks={now} position={where}',
                  flush=True)
            ticks, position, step = now, where, new_step
        now, where = map(int, expect(rf'running={generation} ticks=(\d+) position=(-?\d+)'))
        if now <= ticks or where != position + (now - ticks) * step:
            raise RuntimeError('Final build did not take effect')
        # A bad edit can stall the application's state. The host must still
        # observe new builds, even if ticks stops at a non-polling boundary.
        stalled = generation + 1
        save(original.replace(b'++state->ticks;',
                              b'if (state->ticks % 5u) { return; }\n    ++state->ticks;'))
        start, = expect(rf'active={stalled} ticks=(\d+)')
        stopped, = expect(rf'running={stalled} ticks=(\d+)')
        if int(stopped) != int(start) + (int(start) % 5 == 0):
            raise RuntimeError('Stalled edit was not exercised')
        save(original)
        resumed, = expect(rf'active={stalled + 1} ticks=(\d+)')
        if resumed != stopped:
            raise RuntimeError('Stalled state was lost')
        final, = expect(rf'running={stalled + 1} ticks=(\d+)')
        if int(final) <= int(resumed):
            raise RuntimeError('Client did not resume after the repair')
        images = list(marker.parent.glob('*laiue_edit_*'))
        if len(images) > 2:
            raise RuntimeError(f'Retired libraries still present: {images}')
    finally:
        if watcher.poll() is None:
            for path in root.glob('laiue-live-*/run'):
                (path / 'stop').touch()
            try:
                watcher.wait(timeout=10)
            except subprocess.TimeoutExpired:
                watcher.kill()
                watcher.wait()
    if watcher.returncode or list(root.glob('laiue-live-*')):
        raise RuntimeError('Watcher or client did not stop cleanly')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('prefix', type=Path)
    parser.add_argument('--changes', type=int, default=3)
    args = parser.parse_args()
    if args.changes < 1:
        parser.error('Expected at least one successful change')
    with tempfile.TemporaryDirectory(prefix='test-live-') as tmp:
        exercise(args.prefix.resolve(), args.prefix / 'share/laiue/sdk/live_module',
                 Path(tmp).resolve(), args.changes)
