"""Rebuild logic.c while the installed SDK example keeps ticking."""
import argparse
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time

SOURCE = Path(__file__).resolve().parent
LOGIC = SOURCE / 'logic.c'
stopping = False


def stop(signum, frame):
    # Let an in-flight build finish before removing its working directory.
    global stopping
    stopping = True


def build(root, prefix, generation, current):
    # Compile the exact edit we observed, even if the editor saves again.
    # Keep one build graph and change only this translation unit.
    source = root / 'edit.c'
    header = f'#define LAIUE_DEMO_GENERATION {generation}\n#line 1 "logic.c"\n'
    source.write_bytes(header.encode('ascii') + current.removeprefix(b'\xef\xbb\xbf'))
    if generation == 1:
        subprocess.run(['cmake', '-S', str(SOURCE), '-B', str(root),
                        f'-DCMAKE_PREFIX_PATH={prefix}', '-DCMAKE_BUILD_TYPE=Release',
                        f'-DDEMO_SOURCE={source}'], check=True)
    targets = ['live_app', 'laiue_edit'] if generation == 1 else ['laiue_edit']
    subprocess.run(['cmake', '--build', str(root), '--config', 'Release',
                    '--target', *targets], check=True)
    artifacts = [p for p in (root / 'stage').glob('*laiue_edit.*')
                 if p.suffix in ('.dll', '.so', '.dylib')]
    if len(artifacts) != 1:
        raise OSError(f'Expected one library for generation {generation}')
    return artifacts[0]


def publish(run, generation):
    marker = run / 'generation.txt'
    pending = marker.with_suffix('.tmp')
    pending.write_bytes(f'{generation}\n'.encode('ascii'))
    # A Windows reader may briefly hold the marker without delete sharing.
    for attempt in range(10):
        try:
            pending.replace(marker)
            return
        except PermissionError:
            if attempt == 9:
                raise
            time.sleep(0.01)


def retire(run, copies):
    # Never remove an active image or a build the host has not seen yet.
    try:
        ack = (run / 'processed.txt').read_bytes()
        if not ack.endswith(b'\n'):
            return
        processed, active = map(int, ack.split())
    except (OSError, ValueError):
        return
    for number in list(copies):
        if number <= processed and number != active:
            try:
                copies[number].unlink(missing_ok=True)
                del copies[number]
            except PermissionError:
                pass  # Try again on the next build.


def watch(root, prefix):
    run = root / 'run'
    # Pin the client's ABI across edits. The generated edit.c resolves its
    # quoted include in this directory before searching the source folder.
    shutil.copyfile(SOURCE / 'logic.h', root / 'logic.h')
    app = None
    previous = None
    generation = 0
    copies = {}
    try:
        while not stopping and (app is None or app.poll() is None):
            if app and (run / 'stop').exists():
                break
            try:
                current = LOGIC.read_bytes()
            except (FileNotFoundError, PermissionError):
                if app is None:
                    raise
                current = None  # Editors can briefly lock or replace the file.
            if current is not None and current != previous:
                previous = current
                generation += 1
                try:
                    library = build(root, prefix, generation, current)
                    if stopping or (app and app.poll() is not None):
                        break
                    if app and LOGIC.read_bytes() != current:
                        continue  # Another save arrived during the build.
                    retire(run, copies)
                    copies[generation] = run / f'{library.stem}_{generation}{library.suffix}'
                    shutil.copyfile(library, copies[generation])
                    publish(run, generation)
                except subprocess.CalledProcessError as error:
                    if app is None:
                        raise
                    print(f'Generation {generation} skipped: {error}', file=sys.stderr)
                except OSError as error:
                    if app is None:
                        raise
                    print(f'Generation {generation} unavailable: {error}', file=sys.stderr)
                    previous = None
                    time.sleep(1)
                if app is None:
                    exe = 'live_app.exe' if sys.platform == 'win32' else 'live_app'
                    app = subprocess.Popen([str(run / exe)], cwd=run)
            time.sleep(0.15)
    finally:
        if app and app.poll() is None:
            try:
                publish(run, 0)
                app.wait(timeout=5)
            except (OSError, subprocess.TimeoutExpired):
                app.kill()
                app.wait()
    return 0 if stopping else app.returncode


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--prefix', type=Path, required=True, help='Installed SDK prefix')
    args = parser.parse_args()
    signal.signal(signal.SIGINT, stop)
    signal.signal(signal.SIGTERM, stop)
    if hasattr(signal, 'SIGBREAK'):
        signal.signal(signal.SIGBREAK, stop)
    try:
        with tempfile.TemporaryDirectory(prefix='laiue-live-') as directory:
            sys.exit(watch(Path(directory).resolve(), args.prefix.resolve()))
    except (OSError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
