"""Compile a guest call chain and verify a parked thread's restore in a new process."""

import argparse
from collections import Counter
import filecmp
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from gen import Lifter, Module, fname


ROOT = Path(__file__).resolve().parents[1]
BASE = 0x200000


def fixture_source():
    # push {lr}; bl inner; add r0, #3; pop {pc}
    direct = [0xE92D4000, 0xEB000005, 0xE2800003, 0xE8BD8000]
    # push {lr}; blx r4; add r0, #5; pop {pc}
    indirect = [0xE92D4000, 0xE12FFF34, 0xE2800005, 0xE8BD8000]
    # add r0, #1; str r0, [r2]; svc 0x18; add r0, #7; bx lr
    waiter = [0xE2800001, 0xE5820000, 0xEF000018, 0xE2800007, 0xE12FFF1E]
    words = direct + [0] * 4 + indirect + [0] * 4 + waiter
    entries = [BASE, BASE + 0x20, BASE + 0x40]

    module = Module.__new__(Module)
    module.name = 'fixture'
    module.lo = BASE
    module.hi = BASE + 4 * len(words)
    module.words = words
    module.lifter = Lifter(struct.pack(f'<{len(words)}I', *words), BASE, module.lo, module.hi)
    module.cache = {}
    module.data = set()
    module.stats = Counter()
    module.entry_set = set(entries)
    module.resume_owners = {}
    module.tas_continuations = True

    refs = set()
    body = []
    for entry, end in zip(entries, entries[1:] + [module.hi]):
        code, labels, _, tables = module.scan(entry, end)
        body += module.emit_function(entry, end, code, labels, tables, {}, refs)

    assert module.resume_owners == {BASE + 8: BASE, BASE + 0x28: BASE + 0x20, BASE + 0x4c: BASE + 0x40}
    lines = ['#include "tas/continuation.h"']
    lines += [f'void {fname(ref)}(Cpu *c);' for ref in sorted(refs)]
    lines += body
    lines += ['GuestFn fixture_resume_lookup(uint32_t pc) {', '    switch (pc) {']
    lines += [f'    case 0x{pc:x}: return {fname(owner)};' for pc, owner in sorted(module.resume_owners.items())]
    lines += ['    default: return NULL;', '    }', '}', '']
    return '\n'.join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--memory-image', type=Path, help='also verify a guest-memory image from the native replay')
    parser.add_argument('--nvn', action='store_true', help='also rebind the saved NVN allocation state in that image')
    args = parser.parse_args()
    if args.nvn and not args.memory_image:
        parser.error('--nvn needs --memory-image')
    with tempfile.TemporaryDirectory(prefix='mhgu-continuation-') as directory:
        work = Path(directory)
        code = work / 'guest.c'
        code.write_text(fixture_source())
        exe = work / 'test-continuation'
        platform = {'darwin': 'darwin', 'linux': 'linux'}[sys.platform]
        libs = ['-ldl'] if platform == 'linux' else []
        subprocess.run(['clang', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-label', '-pthread', '-Iruntime', '-o', exe, code,
                        'tools/test_tas_continuation.c', 'runtime/tas/continuation.c', 'runtime/tas/cpu_state.c',
                        'runtime/tas/clock.c', 'runtime/tas/scheduler.c', 'runtime/tas/memory_state.c',
                        'runtime/nvn/state.c', 'runtime/nvn/formats.c', f'runtime/platform/{platform}.c', *libs], cwd=ROOT, check=True)
        saved = work / 'parked.bin'
        reference = subprocess.check_output([exe, 'reference'], timeout=15)
        subprocess.run([exe, 'save', saved], check=True, timeout=15)
        restored = subprocess.check_output([exe, 'restore', saved], timeout=15)
        valid = saved.read_bytes()
        corrupted = work / 'corrupted.bin'
        corrupted.write_bytes(valid[:-1])
        subprocess.run([exe, 'reject', corrupted], check=True, timeout=15)
        header = valid.index(b'MHGUMEM\x01') + 8
        corrupted.write_bytes(valid[:header] + struct.pack('<II', 0xfffff000, 0x10000) + valid[header + 8:])
        subprocess.run([exe, 'reject', corrupted], check=True, timeout=15)
        if restored != reference:
            raise SystemExit(f'Restored execution differs.\nReference\n{reference.decode()}\nRestore\n{restored.decode()}')
        print(restored.decode(), end='')
        print('Fresh-process restore matched uninterrupted execution.')
        if args.memory_image:
            recaptured = work / 'guest-memory.bin'
            operation = 'recapture-nvn' if args.nvn else 'recapture-memory'
            subprocess.run([exe, operation, args.memory_image, recaptured], check=True, timeout=120)
            if not filecmp.cmp(args.memory_image, recaptured, shallow=False):
                raise SystemExit('The recaptured guest-memory image differs.')
            print(f'Fresh-process memory recapture matched all {recaptured.stat().st_size:,} bytes.')


if __name__ == '__main__':
    main()
