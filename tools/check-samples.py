#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The PS5 sampling profiler's contract, without a console (#profiler).

Asserts the source keeps its switch and its on-demand arming, then reads a synthetic
samples.bin the way headless/hang_stacks.h writes one and runs the two readers on it:
tools/symbolize-samples.py and tools/samples-timeline.py.  A fake llvm-symbolizer names the
addresses, so the check needs no compiler, ELF toolchain or debug symbols.

  python3 -I tools/check-samples.py
"""
import os, struct, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'headless/hang_stacks.h').read_text()
for marker in ('EDEN_PS5_SAMPLE_ARM', 'EDEN_PS5_SAMPLE_OUT', 'sample_count.store(0',
               'Eden::LogFile(file_name)', 'pthread_kill'):
    assert marker in source, f'headless/hang_stacks.h: {marker} left the profiler'


def elf64(text: bytes) -> bytes:
    """A minimal ELF64 with one .text at 0x400000 and its section-name table."""
    shstr = b'\0.text\0.shstrtab\0'
    text_off, shstr_off, shoff = 0x100, 0x140, 0x200
    ident = b'\x7fELF' + bytes([2, 1, 1]) + b'\0' * 9
    head = ident + struct.pack('<HHIQQQIHHHHHH', 2, 0x3E, 1, 0x400000, 0, shoff, 0, 0x40, 0, 0,
                               0x40, 3, 2)
    sections = b'\0' * 0x40
    sections += struct.pack('<IIQQQQIIQQ', 1, 1, 6, 0x400000, text_off, len(text), 0, 0, 16, 0)
    sections += struct.pack('<IIQQQQIIQQ', 7, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)
    body = bytearray(0x200)
    body[0:len(head)] = head
    body[text_off:text_off + len(text)] = text
    body[shstr_off:shstr_off + len(shstr)] = shstr
    body[shoff:shoff + len(sections)] = sections
    return bytes(body)


text = bytearray(b'\x90' * 0x40)
text[11] = 0xE8  # a call in the last eight bytes of the word at offset 16 (after_call)


def record(us: int, pc: int, frame: int = 0) -> bytes:
    words = [us, pc] + [frame] + [0] * 10 + [0]
    assert len(words) == 14
    return struct.pack('<14Q', *words)


def samples_file(path: Path, broken: bool = False) -> None:
    data = b'THREAD CPUCore_0 4 14\n' + b''.join(record(1_000_000 + i * 2000, 8, 16)
                                                for i in range(4))
    data += b'THREAD GPU 3 14\n' + b''.join(record(1_000_000 + i * 2000, 8) for i in range(3))
    if broken:
        data = data[:-8]
    path.write_bytes(data)


def main() -> None:
    with tempfile.TemporaryDirectory(prefix='check-samples-') as temp:
        temp = Path(temp)
        elf, samples, fake = temp / 'fixture.elf', temp / 'samples.bin', temp / 'bin'
        elf.write_bytes(elf64(bytes(text)))
        samples_file(samples)
        fake.mkdir()
        symbolizer = fake / 'llvm-symbolizer'
        symbolizer.write_text('#!/usr/bin/env python3\n'
                              'import sys\n'
                              'for arg in sys.argv[1:]:\n'
                              '    if arg.startswith("0x"):\n'
                              '        print("fake_alpha\\n/path/fake.c:1:1\\n")\n')
        symbolizer.chmod(0o755)
        env = dict(os.environ, PATH=f'{fake}{os.pathsep}{os.environ.get("PATH", "")}')

        def run(*args):
            return subprocess.run([sys.executable, '-I', *args], capture_output=True, text=True,
                                  env=env)

        named = run(str(root / 'tools/symbolize-samples.py'), str(samples), str(elf), '--top', '5')
        assert named.returncode == 0, named.stderr
        for wanted in ('CPUCore_0', 'GPU', 'fake_alpha', '100.0%'):
            assert wanted in named.stdout, f'symbolize-samples.py: {wanted} missing\n{named.stdout}'

        timeline = run(str(root / 'tools/samples-timeline.py'), str(samples), str(elf),
                       '--from', '0', '--to', '1', '--step', '50')
        assert timeline.returncode == 0, timeline.stderr
        for wanted in ('CPUCore_0', 'GPU', 'fake_alpha'):
            assert wanted in timeline.stdout, f'samples-timeline.py: {wanted} missing\n{timeline.stdout}'

        broken = temp / 'broken.bin'
        samples_file(broken, broken=True)
        refused = run(str(root / 'tools/symbolize-samples.py'), str(broken), str(elf))
        assert refused.returncode != 0, 'a truncated samples.bin was accepted'

    print('PS5 sampler PASS: switch and arming in the source, two threads symbolized, '
          'timeline read, truncated file refused')


if __name__ == '__main__':
    main()
