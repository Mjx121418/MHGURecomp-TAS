#!/usr/bin/env python3
"""Run two isolated fixed-input replays and retain their qualification evidence."""

import argparse
from collections import Counter
import hashlib
from itertools import zip_longest
import json
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess


ROOT = Path(__file__).resolve().parents[1]
EPOCH = 946684800  # 2000-01-01 UTC


def file_hash(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def write_json(path, data):
    with path.open("x", encoding="utf-8") as stream:
        json.dump(data, stream, indent=2, sort_keys=True)
        stream.write("\n")


def files_in(root, ancestors=()):
    real = root.resolve(strict=True)
    if real in ancestors:
        raise ValueError(f"Circular directory link at {root}")
    for path in sorted(root.iterdir()):
        if path.is_dir():
            yield from files_in(path, (*ancestors, real))
        elif path.is_file():
            yield path
        else:
            raise ValueError(f"Expected a regular file or directory at {path}")


def tree_hash(root):
    digest = hashlib.sha256()
    count = 0
    for file in files_in(root):
        row = [file.relative_to(root).as_posix(), file_hash(file)]
        digest.update(json.dumps(row, ensure_ascii=True).encode("ascii") + b"\n")
        count += 1
    return {"sha256": digest.hexdigest(), "files": count}


def tree_stamps(root):
    stamps = {}
    for file in files_in(root):
        stat = file.stat()
        stamps[file] = (stat.st_size, stat.st_mtime_ns, stat.st_ctime_ns)
    return stamps


def movie_checkpoints(movie, prefix):
    with movie.open("rb") as stream:
        header = stream.read(16)
    if len(header) != 16:
        raise ValueError(f"Missing input header in {movie}")
    magic, intervals, event_bytes = struct.unpack("<8sII", header)
    size = movie.stat().st_size
    valid = (magic == b"MHGUTAS1" and event_bytes == 0) or (
        magic == b"MHGUINP2" and event_bytes >= 16 and size <= 64 << 20
    )
    if not valid or not intervals or size != 16 + 24 * intervals + event_bytes:
        raise ValueError(f"Invalid input stream {movie}")
    if prefix is not None and not 1 <= prefix <= intervals + 1:
        raise ValueError(f"--checkpoints must be in [1, {intervals + 1}] for this movie")
    return intervals + 1 if prefix is None else prefix


def checkout():
    def git(*args):
        return subprocess.check_output(["git", *args], cwd=ROOT, stderr=subprocess.DEVNULL, text=True).strip()

    try:
        return {"revision": git("rev-parse", "HEAD"), "dirty": bool(git("status", "--porcelain"))}
    except (OSError, subprocess.CalledProcessError):
        return None


def run_game(args, output, run, env, checkpoints):
    run.mkdir()
    config = run / "mhgurecomp.ini"
    save = run / "save"
    log = run / "runtime.log"
    trace = run / "replay.jsonl"
    shutil.copyfile(output / "initial-config.ini", config)
    shutil.copytree(output / "initial-save", save)
    launch = dict(env, MHGU_GAME_DIR=str(args.data), MHGU_GAME_LIB=str(args.game_lib),
                  MHGU_CONFIG=str(config), MHGU_SAVE_DIR=str(save), MHGU_TAS_INPUT_SCRIPT=str(output / "input-script.bin"),
                  MHGU_TAS_REPLAY_TRACE=str(trace), MHGU_TAS_BOOT_CHECKPOINTS=str(checkpoints),
                  MHGU_TAS_UNIX_EPOCH=str(args.epoch))
    print(f"Running {run}", flush=True)
    with log.open("xb") as stream:
        try:
            result = subprocess.run([str(args.exe)], cwd=run, env=launch, stdout=stream,
                                    stderr=subprocess.STDOUT, timeout=args.timeout)
        except subprocess.TimeoutExpired as error:
            raise ValueError(f"Replay timed out. See {log}") from error
    if result.returncode:
        raise ValueError(f"Replay exited with status {result.returncode}. See {log}")
    if not trace.is_file():
        raise ValueError(f"Replay produced no trace. See {log}")

    device = surface = window = None
    closed = False
    polls = None
    with log.open(encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if line.startswith("[vk] using ") or line == "[nvn] null renderer\n":
                device = line.strip()
            elif line.startswith("[vk] swapchain ") and surface is None:
                surface = line.strip()
            elif line.startswith("[ui] window ") and window is None:
                window = line.strip()
            elif line == "window closed\n":
                closed = True
            elif match := re.fullmatch(r"\[tas\] input polls (\d+) buttons (\d+) sticks (\d+)\n", line):
                polls = tuple(map(int, match.groups()))
    if not closed or polls is None:
        raise ValueError(f"Missing controlled shutdown or input receipt. See {log}")
    if args.headless and device != "[nvn] null renderer":
        raise ValueError(f"Headless replay requires a NULL_GPU build. See {log}")
    if not args.headless and (device is None or not device.startswith("[vk] using ") or not surface):
        raise ValueError(f"No Vulkan device and swapchain were logged. See {log}")
    return {"device": device, "swapchain": surface, "window": window, "controller_polls": polls,
            "final_save": tree_hash(save)}


def compare_traces(first, second, expected, epoch):
    counts = Counter()
    tick = 0
    checkpoint = None
    digest = hashlib.sha256()
    header = {"kind": "header", "format": "mhgu-tas-replay-v1", "unix_epoch": epoch, "checkpoints": expected}
    with first.open("rb") as a, second.open("rb") as b:
        for number, (left, right) in enumerate(zip_longest(a, b), 1):
            if left != right:
                raise ValueError(f"Trace difference at line {number} after checkpoint {counts['checkpoint']} "
                                 f"at tick {tick}\nfirst  {left!r:.240}\nsecond {right!r:.240}")
            digest.update(left)
            row = json.loads(left)
            if not isinstance(row, dict):
                raise ValueError(f"Invalid trace record at line {number}")
            if number == 1:
                if row != header:
                    raise ValueError(f"Unexpected replay trace header in {first}")
                continue
            kind = row.get("kind")
            if kind == "end":
                if row.get("checkpoints") != expected or counts["checkpoint"] != expected or a.read(1) or b.read(1):
                    raise ValueError("Trace ended at the wrong checkpoint or has trailing data")
                return {"sha256": digest.hexdigest(), "records": dict(counts), "last_checkpoint": checkpoint}
            if kind not in {"dispatch", "wait", "wake", "device", "checkpoint"} or row["tick"] < tick:
                raise ValueError(f"Invalid trace record at line {number}")
            tick = row["tick"]
            counts[kind] += 1
            if kind == "checkpoint":
                if row["index"] != counts[kind]:
                    raise ValueError(f"Missing or out-of-order checkpoint at line {number}")
                checkpoint = row
    raise ValueError("Trace has no end record")


def qualify(args):
    args.exe = args.exe.resolve(strict=True)
    extension = {"Darwin": ".dylib", "Windows": ".dll"}.get(platform.system(), ".so")
    args.game_lib = (args.game_lib or args.exe.with_name(f"mhgugame{extension}")).resolve(strict=True)
    args.data = args.data.resolve(strict=True)
    save = args.save.resolve(strict=True)
    config = args.config.resolve(strict=True)
    movie = args.movie.resolve(strict=True)
    output = args.output.resolve()
    data_trees = {name: args.data / name for name in ("exefs", "romfs")}
    if any(output.is_relative_to(root.resolve()) for root in (save, *data_trees.values())):
        raise ValueError("Place the output outside the original save and the game-data trees")
    if not (args.data / "exefs/main").is_file():
        raise ValueError(f"Game data is missing exefs/main in {args.data}")
    expected = movie_checkpoints(movie, args.checkpoints)
    output.mkdir(parents=True)
    shutil.copyfile(movie, output / "input-script.bin")
    shutil.copyfile(config, output / "initial-config.ini")
    shutil.copytree(save, output / "initial-save")

    env = {key: value for key, value in os.environ.items() if not key.startswith(("MHGU_", "SDL_"))}
    env["TZ"] = "UTC"
    if args.headless:
        env.update(SDL_VIDEODRIVER="offscreen", SDL_AUDIODRIVER="dummy", MHGU_HIDDEN="1", MHGU_NO_AUDIO="1")
    elif platform.system() == "Darwin":
        env["SDL_VIDEODRIVER"] = "cocoa"
    print("Hashing game data", flush=True)
    stamps = {name: tree_stamps(path) for name, path in data_trees.items()}
    binaries = {"executable": file_hash(args.exe), "game_library": file_hash(args.game_lib)}
    manifest = {
        "format": "mhgu-tas-qualification-v1", "checkout": checkout(), "checkpoints": expected,
        "platform": platform.system(), "architecture": platform.machine(), "system_release": platform.release(),
        "unix_epoch": args.epoch, "renderer": "null" if args.headless else "vulkan",
        "environment": {key: value for key, value in env.items()
                        if key == "TZ" or key.startswith(("MHGU_", "SDL_", "VK_", "MVK_"))},
        "paths": {"data": str(args.data), "executable": str(args.exe), "game_library": str(args.game_lib)},
        "sha256": {**binaries, "movie": file_hash(output / "input-script.bin"),
                   "config": file_hash(output / "initial-config.ini")},
        "initial_save": tree_hash(output / "initial-save"),
        "game_data": {name: tree_hash(path) for name, path in data_trees.items()},
    }
    write_json(output / "manifest.json", manifest)

    def check_shared_inputs():
        for name, path in data_trees.items():
            current = tree_stamps(path)
            if current != stamps[name]:
                # Shared mounts can refresh metadata without changing the files' contents.
                print(f"Rechecking {name} after a metadata change", flush=True)
                if tree_hash(path) != manifest["game_data"][name] or current != tree_stamps(path):
                    raise ValueError(f"Game data changed during qualification at {path}")
                stamps[name] = current
        if binaries != {"executable": file_hash(args.exe), "game_library": file_hash(args.game_lib)}:
            raise ValueError("The executable or game library changed during qualification")
        if (file_hash(output / "input-script.bin") != manifest["sha256"]["movie"] or
                file_hash(output / "initial-config.ini") != manifest["sha256"]["config"] or
                tree_hash(output / "initial-save") != manifest["initial_save"]):
            raise ValueError("The copied movie, config or initial save changed during qualification")

    runs = [output / "first", output / "second"]
    results = []
    try:
        check_shared_inputs()
        for run in runs:
            results.append(run_game(args, output, run, env, expected))
            check_shared_inputs()
        trace = compare_traces(*(run / "replay.jsonl" for run in runs), expected, args.epoch)
        if results[0] != results[1]:
            raise ValueError("Renderer, window, controller polls or final save differs between replays")
    except (OSError, ValueError, KeyError, TypeError) as error:
        write_json(output / "result.json", {"match": False, "error": str(error), "runs": results})
        raise
    write_json(output / "result.json", {"match": True, "trace": trace, "runs": results})
    print(f"Matched {expected} checkpoints on {results[0]['device']}. Evidence in {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=ROOT / "build/mhgurecomp")
    parser.add_argument("--game-lib", type=Path, help="defaults to the game library beside the executable")
    parser.add_argument("--data", type=Path, required=True, help="game dump with exefs and romfs")
    parser.add_argument("--movie", type=Path, required=True, help="raw binary TAS input stream")
    parser.add_argument("--save", type=Path, required=True, help="initial save directory containing save_0")
    parser.add_argument("--config", type=Path, required=True, help="initial settings file")
    parser.add_argument("--output", type=Path, required=True, help="new directory for the qualification evidence")
    parser.add_argument("--checkpoints", type=int, help="replay a prefix instead of the full movie")
    parser.add_argument("--epoch", type=int, default=EPOCH, help="guest start time in Unix seconds")
    parser.add_argument("--timeout", type=int, default=900, help="seconds allowed per launch")
    parser.add_argument("--headless", action="store_true", help="test a NULL_GPU build without a window or audio device")
    args = parser.parse_args()
    if args.timeout <= 0 or args.epoch < 0:
        parser.error("--timeout must be positive and --epoch must be nonnegative")
    try:
        qualify(args)
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.exit(1, f"TAS qualification failed: {error}\n")


if __name__ == "__main__":
    main()
