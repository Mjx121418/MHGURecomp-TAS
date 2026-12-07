#!/usr/bin/env python3
"""Save and resume a native headless replay, then compare the trace, saves and optional graphics output."""

import argparse
import hashlib
import itertools
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def run_game(args, scratch, action):
    folder = scratch / action
    folder.mkdir()
    shutil.copytree(args.save, folder / 'save')
    env = {key: value for key, value in os.environ.items() if not key.startswith('MHGU_')}
    env.update(SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy', MHGU_NO_AUDIO='1',
               MHGU_HIDDEN='1', MHGU_SAVE_DIR=str(folder / 'save'),
               MHGU_TAS_INPUT_SCRIPT=str(args.input_script), MHGU_TAS_REPLAY_TRACE=str(folder / 'replay.jsonl'))
    if args.checkpoints is not None:
        env['MHGU_TAS_BOOT_CHECKPOINTS'] = str(args.checkpoints)
    if args.graphics:
        env['MHGU_TAS_FRAME_TRACE'] = str(folder / 'frames.txt')
        env['MHGU_TAS_GPU_AUDIT'] = str(args.checkpoint)
    state = scratch / 'native.state'
    if action == 'reference':
        env.update(MHGU_TAS_SAVE_STATE=str(state), MHGU_TAS_SAVE_CHECKPOINT=str(args.checkpoint))
    else:
        env['MHGU_TAS_LOAD_STATE'] = str(state)
    print(f'Running {action} replay in {folder}', flush=True)
    with (folder / 'runtime.log').open('wb') as log:
        subprocess.run([args.executable, args.game], cwd=folder, env=env, stdout=log,
                       stderr=subprocess.STDOUT, timeout=args.timeout, check=True)
    return folder


def compare_traces(reference, resumed, checkpoint):
    anchor = f'{{"kind":"checkpoint","index":{checkpoint},'.encode()
    count = 0
    with reference.open('rb') as base, resumed.open('rb') as restored:
        header = next(base, None)
        if header is None or header != next(restored, None):
            raise ValueError('The replay headers differ.')
        start = next((row for row in base if row.startswith(anchor)), None)
        if start is None:
            raise ValueError('The uninterrupted run never reached the saved checkpoint.')
        last = None
        for count, (expected, actual) in enumerate(itertools.zip_longest(itertools.chain((start,), base), restored), 1):
            if expected != actual:
                raise ValueError(f'Replay record {count} after restore differs.\nExpected {expected!r}\nActual {actual!r}')
            last = actual
    if not last or json.loads(last).get('kind') != 'end' or count < 3:
        raise ValueError('The resumed trace ended before completing replay.')
    return count, json.loads(last)['checkpoints']


def compare_frames(reference, resumed, checkpoint):
    with reference.open('rb') as base, resumed.open('rb') as restored:
        suffix = itertools.dropwhile(lambda row: int(row.split()[0]) < checkpoint, base)
        count = 0
        for count, (expected, actual) in enumerate(itertools.zip_longest(suffix, restored), 1):
            if expected != actual:
                raise ValueError(f'Present {count} after restore differs.\nExpected {expected!r}\nActual {actual!r}')
    if not count:
        raise ValueError('No presents were compared after the checkpoint.')
    return count


def read_texture_audit(path, checkpoint):
    prefix = f'[gpu-audit] checkpoint={checkpoint} '
    textures = {}
    total = None
    with path.open(encoding='utf-8', errors='replace') as log:
        for line in log:
            if not line.startswith(prefix):
                continue
            fields = dict(pair.split('=', 1) for pair in line[len(prefix):].split())
            if 'gpu_owned' in fields:
                total = int(fields['gpu_owned'])
                break
            texture = int(fields.pop('id'))
            if fields['status'] != 'copied' or texture in textures:
                raise ValueError(f'Could not verify GPU texture {texture} at checkpoint {checkpoint} in {path}.')
            textures[texture] = fields
    if total != len(textures):
        raise ValueError(f'Incomplete texture audit at checkpoint {checkpoint} in {path}.')
    return textures


def compare_textures(reference, resumed, checkpoint):
    expected = read_texture_audit(reference, checkpoint)
    actual = read_texture_audit(resumed, checkpoint)
    for texture in sorted(expected.keys() | actual.keys()):
        if expected.get(texture) != actual.get(texture):
            raise ValueError(f'GPU texture {texture} at checkpoint {checkpoint} differs after restore.\n'
                             f'Expected {expected.get(texture)!r}\nActual {actual.get(texture)!r}')
    return len(expected)


def save_digest(root):
    files = {}
    for path in root.rglob('*'):
        relative = path.relative_to(root)
        if path.is_dir():
            files[relative] = None
        elif path.is_file():
            with path.open('rb') as file:
                digest = hashlib.sha256()
                for chunk in iter(lambda: file.read(1 << 20), b''):
                    digest.update(chunk)
                files[relative] = digest.hexdigest()
        else:
            raise ValueError(f'Unsupported item in save directory {path}')
    return files


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--executable', required=True, type=Path, help='executable with TAS continuations')
    parser.add_argument('--game', required=True, type=Path, help='folder containing exefs and romfs')
    parser.add_argument('--input-script', required=True, type=Path)
    parser.add_argument('--save', required=True, type=Path)
    parser.add_argument('--checkpoint', required=True, type=int)
    parser.add_argument('--checkpoints', type=int, help='end both runs at this checkpoint')
    parser.add_argument('--graphics', action='store_true', help='verify headless Vulkan textures and presented frames')
    parser.add_argument('--timeout', type=int, default=1800, help='per-run timeout in seconds')
    parser.add_argument('--keep', action='store_true', help='keep the state, logs and traces after success')
    args = parser.parse_args()
    if args.checkpoint < 1 or args.timeout < 1:
        parser.error('checkpoint and timeout must be positive')
    if args.checkpoints is not None and args.checkpoints <= args.checkpoint:
        parser.error('the run must end after the saved checkpoint')
    for field in ('executable', 'game', 'input_script', 'save'):
        setattr(args, field, getattr(args, field).resolve(strict=True))
    scratch = Path(tempfile.mkdtemp(prefix='mhgu-native-state-')).resolve()
    try:
        reference = run_game(args, scratch, 'reference')
        resumed = run_game(args, scratch, 'resumed')
        count, end = compare_traces(reference / 'replay.jsonl', resumed / 'replay.jsonl', args.checkpoint)
        if args.graphics:
            textures = compare_textures(reference / 'runtime.log', resumed / 'runtime.log', args.checkpoint)
            frames = compare_frames(reference / 'frames.txt', resumed / 'frames.txt', args.checkpoint)
        if save_digest(reference / 'save') != save_digest(resumed / 'save'):
            raise ValueError('The final save directories differ.')
    except (OSError, subprocess.SubprocessError, ValueError) as error:
        raise SystemExit(f'{error}\nCheck the artifacts in {scratch}') from error
    print(f'Matched {count:,} replay records from checkpoint {args.checkpoint:,} through {end:,}, and the final saves.')
    if args.graphics:
        print(f'Matched {textures:,} GPU-owned textures at the restored checkpoint.')
        print(f'Matched {frames:,} presents, starting with the first one after restore.')
    if args.keep:
        print(f'Artifacts are in {scratch}')
    else:
        shutil.rmtree(scratch)


if __name__ == '__main__':
    main()
