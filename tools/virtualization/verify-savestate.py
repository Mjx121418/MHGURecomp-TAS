#!/usr/bin/env python3
"""Drive the VM launcher through the same protocol as TAS Studio."""

import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import secrets
import socket
import struct
import subprocess
import tempfile
import time


class Session:
    def __init__(self, connection, timeout):
        self.connection = connection
        self.timeout = timeout
        self.last_frame = 0

    def read(self, size):
        data = bytearray(size)
        view = memoryview(data)
        while view:
            received = self.connection.recv_into(view)
            if received == 0:
                raise ConnectionError("The TAS launcher disconnected")
            view = view[received:]
        return data

    def exchange(self, kind, payload=b"", expected=(0x80,)):
        self.connection.sendall(struct.pack(">BI", kind, len(payload)) + payload)
        reply, size = struct.unpack(">BI", self.read(5))
        if size > 64 << 20:
            raise ValueError("Oversized TAS reply")
        body = self.read(size)
        if reply == 0x81:
            raise RuntimeError(body.decode())
        if reply not in expected:
            raise ValueError(f"Unexpected TAS reply {reply:#x}")
        return reply, body

    def checkpoint(self, index=None):
        deadline = time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            _, data = self.exchange(1, expected=(0x82,))
            state = json.loads(data)
            if state["mode"] == "paused" and not state["pending"]:
                if index is None or state["checkpoint"] == index:
                    if state.get("supportsSavestates") is not True:
                        raise RuntimeError("The launcher did not advertise VM savestates")
                    return state
            time.sleep(0.025)
        raise TimeoutError(f"The VM did not pause at checkpoint {index}")

    def step(self, state, count=1):
        self.exchange(5, struct.pack(">I", count))
        return self.checkpoint(state["checkpoint"] + count)

    def frame_hash(self):
        reply, frame = self.exchange(2, struct.pack(">Q", self.last_frame), (0x80, 0x83))
        if reply == 0x80 and not frame:
            return None
        if reply != 0x83 or len(frame) < 17:
            raise ValueError("Invalid preview reply")
        number, width, height = struct.unpack_from(">QII", frame)
        if number <= self.last_frame or not width or not height or len(frame) != 17 + width * height * 4:
            raise ValueError("Invalid preview dimensions or frame number")
        self.last_frame = number
        return hashlib.sha256(frame).hexdigest()

    def movie_hash(self):
        _, movie = self.exchange(7, expected=(0x84,))
        if len(movie) < 16 or movie[:8] not in (b"MHGUTAS1", b"MHGUINP2"):
            raise ValueError("Invalid recorded movie")
        return hashlib.sha256(movie).hexdigest()


@contextmanager
def launch(executable, timeout, slot=None):
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(1)
        token = secrets.token_hex(16)
        env = dict(os.environ, MHGU_TAS_FRONTEND_PORT=str(listener.getsockname()[1]),
                   MHGU_TAS_FRONTEND_TOKEN=token)
        env.pop("MHGU_TAS_VZ_LOAD", None)
        if slot is not None:
            env["MHGU_TAS_VZ_LOAD"] = str(slot)
        with subprocess.Popen([executable], env=env) as process:
            try:
                deadline = time.monotonic() + timeout
                while True:
                    try:
                        connection, _ = listener.accept()
                        break
                    except TimeoutError:
                        status = process.poll()
                        if status is not None:
                            raise RuntimeError(f"The VM launcher exited with status {status}")
                        if time.monotonic() >= deadline:
                            raise TimeoutError("The VM launcher did not connect")
                with connection:
                    connection.settimeout(max(timeout, 300))
                    session = Session(connection, timeout)
                    if session.read(43) != b"MHGUTAS1-UI" + token.encode():
                        raise RuntimeError("The VM launcher handshake did not match")
                    yield session
                    session.exchange(8)
                if process.wait(15) != 0:
                    raise RuntimeError(f"The VM launcher exited with status {process.returncode}")
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()


def trace(session, state, frames):
    rows = []
    for offset in range(frames):
        # Repeat the same latched input changes after each load.
        buttons = 0x0002 if offset % 4 == 2 else 0
        session.exchange(6, struct.pack(">Hhhhh", buttons, 0, 0, 0, 0))
        state = session.step(state)
        rows.append((state, session.frame_hash()))
    return rows


def compare(session, label, state, frame, reference, movie):
    restored = session.checkpoint(state["checkpoint"])
    if restored != state or session.frame_hash() != frame:
        raise RuntimeError(f"{label} restored different checkpoint state or preview pixels")
    actual = trace(session, restored, len(reference))
    for expected, observed in zip(reference, actual, strict=True):
        expected_state, expected_preview = expected
        observed_state, observed_preview = observed
        index = expected_state["checkpoint"]
        if expected_state != observed_state:
            raise RuntimeError(f"{label} replay differed at checkpoint {index}")
        if expected_preview != observed_preview:
            raise RuntimeError(f"{label} preview differed at checkpoint {index}: "
                               f"expected {expected_preview}, got {observed_preview}")
    if session.movie_hash() != movie:
        raise RuntimeError(f"{label} recorded a different input movie")
    print(f"{label} matched {len(reference)} checkpoints, previews, and the input movie", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("launcher", type=Path)
    parser.add_argument("--warmup", type=int, default=60)
    parser.add_argument("--frames", type=int, default=12)
    parser.add_argument("--timeout", type=int, default=120)
    args = parser.parse_args()
    if min(args.warmup, args.frames, args.timeout) < 1:
        parser.error("Frame counts and timeout must be positive")

    executable = args.launcher.resolve()
    with tempfile.TemporaryDirectory(prefix="mhgu-vz-save-") as directory:
        slot = Path(directory) / "slot.mhgu-state"
        with launch(executable, args.timeout) as session:
            state = session.step(session.checkpoint(), args.warmup)
            frame = session.frame_hash()
            if frame is None:
                raise RuntimeError("No preview at the saved checkpoint. Use a later --warmup.")
            session.exchange(9, os.fsencode(slot))
            reference = trace(session, state, args.frames)
            if not any(pixels is not None for _, pixels in reference):
                raise RuntimeError("The replay produced no new previews")
            movie = session.movie_hash()
            session.exchange(10, os.fsencode(slot))
            session.last_frame = 0
            compare(session, "In-session restore", state, frame, reference, movie)
        with launch(executable, args.timeout, slot) as session:
            compare(session, "Fresh-process restore", state, frame, reference, movie)


if __name__ == "__main__":
    main()
