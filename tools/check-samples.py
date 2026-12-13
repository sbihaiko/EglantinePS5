#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The PS5 sampling profiler's contract, without a console (#profiler).

Three contracts, each one narrow enough to read:

names
  headless/sample_name.h compiles as a host program.  A configured name without an extension
  gets .bin; a trailing dot and a dot that starts the last path component are no extension; arm
  mode adds -<sequence> before the extension.  The program returns nonzero and names the case
  that broke.

sampler
  headless/hang_stacks.h still holds the profiler's pieces.  Each marker below is one line of the
  sampler's own code, not a copy of it: the arm switch, the output switch, the log-dir
  resolution, the per-window count reset, the signal that takes a sample, and the include that
  keeps the name rule in sample_name.h.  A rename or a removal fails here with the marker that
  went missing.  The check also reads SampleWords from the header and holds the readers to it.

readers
  tools/symbolize-samples.py and tools/samples-timeline.py read a synthetic samples.bin: 14-word
  records are accepted, a truncated file and a record with another word count are refused with an
  error that names the fault.  A fake llvm-symbolizer names the addresses, so no debug symbols
  are needed.

  python3 -I tools/check-samples.py
"""
import os, re, shutil, struct, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
SAMPLE_WORDS = 14  # headless/hang_stacks.h's SampleWords

# The sampler's contract: what the profiler cannot lose, one marker a line.
SAMPLER_CONTRACT = {
    'the arm-file switch': 'EDEN_PS5_SAMPLE_ARM',
    'the output-name switch': 'EDEN_PS5_SAMPLE_OUT',
    'the log-dir resolution': 'Eden::LogFile(file_name)',
    'the per-window count reset': 'sample_count.store(0',
    'the signal that takes a sample': 'pthread_kill(slots[picked[p]].thread, SIGUSR1)',
    'the name rule in sample_name.h': '#include "sample_name.h"',
}


def compiler() -> list:
    """The host C++ compiler, the same one CI's host job and a Mac both have."""
    for name in ('clang++-18', 'clang++', 'g++', 'c++'):
        if shutil.which(name):
            return [name]
    raise SystemExit('check-samples: no C++ compiler (tried clang++-18, clang++, g++, c++)')


NAME_PROGRAM = r'''
#include "sample_name.h"
#include <cstdio>
#include <string>

namespace {
int failures;
void expect(const char* configured, const char* sequence, const char* wanted) {
    const std::string got = Eden::HangStacks::SampleFileName(configured, sequence);
    if (got == wanted) return;
    std::fprintf(stderr, "SampleFileName(\"%s\", \"%s\") = \"%s\"; wanted \"%s\"\n",
                 configured != nullptr ? configured : "(null)",
                 sequence != nullptr ? sequence : "(null)", got.c_str(), wanted);
    ++failures;
}
}  // namespace

int main() {
    // The default, in fixed mode and in arm mode.
    expect(nullptr, nullptr, "samples.bin");
    expect("", nullptr, "samples.bin");
    // A name without an extension gets .bin.
    expect("samples", nullptr, "samples.bin");
    expect("samples", "3", "samples-3.bin");
    // A dot at the last position, or directly after the last separator, is no extension.
    expect("samples.", nullptr, "samples.bin");
    expect("samples.", "3", "samples-3.bin");
    expect("/data/logs/.run", nullptr, "/data/logs/.run.bin");
    // A dot that belongs to a directory is not the file's extension.
    expect("/data/logs/v1.2/run", nullptr, "/data/logs/v1.2/run.bin");
    // A real extension stays, and arm mode puts its sequence before it.
    expect("/data/logs/run.bin", nullptr, "/data/logs/run.bin");
    expect("/data/logs/run.bin", "7", "/data/logs/run-7.bin");
    expect("run.tar.gz", "2", "run.tar-2.gz");
    return failures == 0 ? 0 : 1;
}
'''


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


def record(us: int, pc: int, frame: int = 0, words: int = SAMPLE_WORDS) -> bytes:
    values = [us, pc] + [frame] + [0] * (words - 3)
    assert len(values) == words
    return struct.pack(f'<{words}Q', *values)


def samples_data(words: int = SAMPLE_WORDS) -> bytes:
    """Two THREAD records; `words` is what the header promises (and the records hold)."""
    def header(name: str, count: int) -> bytes:
        return f'THREAD {name} {count} {words}\n'.encode()

    return (header('CPUCore_0', 4)
            + b''.join(record(1_000_000 + i * 2000, 8, 16, words) for i in range(4))
            + header('GPU', 3)
            + b''.join(record(1_000_000 + i * 2000, 8, 0, words) for i in range(3)))


def check_sampler_contract() -> None:
    source = (root / 'headless/hang_stacks.h').read_text()
    for what, marker in SAMPLER_CONTRACT.items():
        assert marker in source, f'headless/hang_stacks.h no longer has {what}: {marker!r} missing'
    words = re.search(r'inline constexpr unsigned SampleWords = (\d+)', source)
    assert words is not None, 'headless/hang_stacks.h has no SampleWords constant'
    assert int(words.group(1)) == SAMPLE_WORDS, \
        f'the readers expect {SAMPLE_WORDS} words, hang_stacks.h says {words.group(1)}'


def check_names(work: Path) -> None:
    source, binary = work / 'sample-name-check.cpp', work / 'sample-name-check'
    source.write_text(NAME_PROGRAM)
    built = subprocess.run([*compiler(), '-std=c++20', '-Wall', '-Wextra', '-Werror',
                            '-I', str(root / 'headless'), str(source), '-o', str(binary)],
                           capture_output=True, text=True)
    assert built.returncode == 0, f'headless/sample_name.h does not compile:\n{built.stderr}'
    result = subprocess.run([str(binary)], capture_output=True, text=True)
    assert result.returncode == 0, \
        f'headless/sample_name.h broke the output-name rule:\n{result.stderr}'


def check_readers(work: Path) -> None:
    elf, samples, fake = work / 'fixture.elf', work / 'samples.bin', work / 'bin'
    elf.write_bytes(elf64(bytes(text)))
    samples.write_bytes(samples_data())
    fake.mkdir()
    symbolizer = fake / 'llvm-symbolizer'
    symbolizer.write_text('#!/usr/bin/env python3\n'
                          'import sys\n'
                          'for arg in sys.argv[1:]:\n'
                          '    if arg.startswith("0x"):\n'
                          '        print("fake_alpha\\n/path/fake.c:1:1\\n")\n')
    symbolizer.chmod(0o755)
    env = dict(os.environ, PATH=f'{fake}{os.pathsep}{os.environ.get("PATH", "")}')

    def run(script: str, path: Path, *extra: str):
        return subprocess.run([sys.executable, '-I', str(root / 'tools' / script),
                               str(path), str(elf), *extra],
                              capture_output=True, text=True, env=env)

    named = run('symbolize-samples.py', samples, '--top', '5')
    assert named.returncode == 0, named.stderr
    for wanted in ('CPUCore_0', 'GPU', 'fake_alpha', '100.0%'):
        assert wanted in named.stdout, f'symbolize-samples.py: {wanted} missing\n{named.stdout}'

    timeline = run('samples-timeline.py', samples, '--from', '0', '--to', '1', '--step', '50')
    assert timeline.returncode == 0, timeline.stderr
    for wanted in ('CPUCore_0', 'GPU', 'fake_alpha'):
        assert wanted in timeline.stdout, f'samples-timeline.py: {wanted} missing\n{timeline.stdout}'

    broken = work / 'broken.bin'
    broken.write_bytes(samples_data()[:-8])
    short = work / 'short.bin'
    short.write_bytes(samples_data(words=13))
    long = work / 'long.bin'
    long.write_bytes(samples_data(words=15))
    readers = (('symbolize-samples.py', ()),
               ('samples-timeline.py', ('--from', '0', '--to', '1')))
    for script, extra in readers:
        refused = run(script, broken, *extra)
        assert refused.returncode != 0, f'{script} accepted a truncated samples.bin'
        assert 'truncat' in refused.stderr.lower(), \
            f'{script} refused the truncated file for another reason:\n{refused.stderr}'
        for path in (short, long):
            refused = run(script, path, *extra)
            assert refused.returncode != 0, \
                f'{script} accepted a {path.stem} record ({path.name})'
            assert '14 words' in refused.stderr.lower(), \
                f'{script} refused {path.name} without naming the word count:\n{refused.stderr}'


def main() -> None:
    check_sampler_contract()
    with tempfile.TemporaryDirectory(prefix='check-samples-') as directory:
        work = Path(directory)
        check_names(work)
        check_readers(work)
    print('PS5 sampler PASS: names compiled, sampler contract held, 14-word records read, '
          'truncated and short records refused')


if __name__ == '__main__':
    main()
