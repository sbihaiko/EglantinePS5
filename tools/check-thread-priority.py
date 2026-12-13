#!/usr/bin/env python3
"""(#116) Thread priorities and movie decoder knobs on the console, with mocked kernel APIs.

Compiles headless/thread_priority.h against a fake pthread_getschedparam/pthread_setschedparam,
compiles the decode-ahead and frame-delay parsers out of their sources, and checks that the
callers reach them only on the console."""
from pathlib import Path
import re, subprocess, tempfile

root = Path(__file__).resolve().parents[1]
header = root / 'headless/thread_priority.h'
assert header.exists(), 'headless/thread_priority.h is missing: no console priority branch'
src = root / 'Eglantine/src'


def body_of(text, signature):
    """The function that starts with `signature`, through its closing brace."""
    at = text.index(signature)
    open_at = text.index('{', at)
    depth = 0
    for i in range(open_at, len(text)):
        depth += {'{': 1, '}': -1}.get(text[i], 0)
        if depth == 0:
            return text[at:i + 1]
    raise AssertionError(f'unbalanced braces after {signature}')


def ps5_block_after(text, anchor):
    """The `#else // PS5` part of the first console block after `anchor`."""
    at = text.index(anchor)
    start = text.index('#if !defined(__PROSPERO__) // not PS5', at)
    end = text.index('#endif // PS5', start)
    assert start - at < 600, f'no console block right after {anchor}'
    return text[start:end]


gsv = (src / 'core/hle/service/nx2_gsv.h').read_text()
decoder = (src / 'video_core/host1x/nx2_video_decoder.cpp').read_text()
ahead = body_of(gsv, 'static size_t DecodedAheadFrom(const char* value)')
delay = body_of(decoder, 'std::optional<int> FrameDelayFrom(const char* value)')

code = r'''
#include <pthread.h>
#include <sched.h>
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <thread>
static int fake_policy = 1, fake_priority = 700, get_error = 0, refuse = 0, sets = 0;
static int fake_get(pthread_t, int* policy, sched_param* param) {
    if (get_error) return get_error;
    *policy = fake_policy;
    param->sched_priority = fake_priority;
    return 0;
}
static int fake_set(pthread_t, int policy, const sched_param* param) {
    ++sets;
    if (refuse) return refuse;
    assert(policy == fake_policy);
    fake_priority = param->sched_priority;
    return 0;
}
#define pthread_getschedparam fake_get
#define pthread_setschedparam fake_set
#define sched_get_priority_min(p) 256
#define sched_get_priority_max(p) 767
#include "@HEADER@"
using namespace Eden::ThreadPriority;
struct Owner {
@AHEAD@
};
@DELAY@
template <typename F> static void OnThread(F f) { std::thread(f).join(); }
static unsigned legacy_calls = 0;
// The generic branch's SCHED_OTHER call, as Common::SetCurrentThreadPriority made it before.
static int Legacy(unsigned level) {
    ++legacy_calls;
    fake_policy = 2;
    fake_priority = static_cast<int>(level);
    return 0;
}
static void Reset() { fake_policy = 1; fake_priority = 700; get_error = 0; refuse = 0; sets = 0; }
int main() {
    // The parser: EDEN_PS5_PLACE separators, signed decimal steps, other names and junk skipped.
    assert(OverrideStep("audio=-25/nx2:vdec=+10;AudioManager=-5", "nx2:vdec") == 10);
    assert(OverrideStep("audio=-25/nx2:vdec=+10;AudioManager=-5", "AudioManager") == -5);
    assert(OverrideStep("audio=-25", "audio") == -25);
    assert(OverrideStep("audio=-25", "aud") == std::nullopt);
    assert(OverrideStep("audio=x/audio=7", "audio") == 7);
    assert(OverrideStep("audio=/audio=-/audio=12345", "audio") == std::nullopt);
    assert(OverrideStep(nullptr, "audio") == std::nullopt);
    assert(OverrideStep("=3", "") == std::nullopt);
    assert(LadderDirection(nullptr) == 0 && LadderDirection("0") == 0 && LadderDirection("") == 0);
    assert(LadderDirection("1") == 1 && LadderDirection("-1") == -1 && LadderDirection("2") == 0);
    // Default: nothing changes. With the ladder the level's step; mirrored with -1; a name in
    // EDEN_PS5_PRIO wins with or without the ladder.
    assert(ChooseStep(nullptr, nullptr, "audio", -20) == std::nullopt);
    assert(ChooseStep(nullptr, "1", "audio", -20) == -20);
    assert(ChooseStep(nullptr, "-1", "audio", -20) == 20);
    assert(ChooseStep("audio=-5", nullptr, "audio", -20) == -5);
    assert(ChooseStep("audio=-5", "1", "audio", -20) == -5);
    assert(ChooseStep("audio=-5", "1", "VkShaderCpu", 40) == 40);
    assert(kLevelSteps[0] == 40 && kLevelSteps[1] == 0 && kLevelSteps[2] == -20 &&
           kLevelSteps[3] == -30 && kLevelSteps[4] == -40);
    assert(kDecoderStep > kLevelSteps[1] && kDecoderStep < kLevelSteps[0]);
    // Phase 0: no switch, the old call runs as before and the line reports what it did.
    Reset();
    unsetenv("EDEN_PS5_PRIO_LADDER");
    unsetenv("EDEN_PS5_PRIO");
    OnThread([] { assert(ApplyLevel("p0", 2, Legacy) == 0); assert(ApplyLevel("p0", 2, Legacy) == 0); });
    assert(sets == 0 && legacy_calls == 2 && fake_priority == 2);
    Reset();
    OnThread([] { assert(ApplyLevel("p0b", 2) == 0); });
    assert(sets == 0 && fake_priority == 700);
    assert(process_base.load() == 700);
    // Ladder: first priority + step, from the first priority on each later call, not stacked.
    Reset();
    setenv("EDEN_PS5_PRIO_LADDER", "1", 1);
    OnThread([] {
        assert(ApplyLevel("audio", 2, Legacy) == 0);
        assert(legacy_calls == 2);
        assert(fake_priority == 680);
        assert(ApplyLevel("audio", 2) == 0);
        assert(fake_priority == 680 && sets == 1);
        assert(ApplyLevel("audio", 0) == 0);
        assert(fake_priority == 740);
        assert(ApplyLevel("audio", 99) == 0);  // out of range reads as Normal
        assert(fake_priority == 700);
    });
    Reset();
    OnThread([] { assert(Apply("nx2:vdec", "Decoder", kDecoderStep) == 0); assert(fake_priority == 720); });
    // From the process's first priority, not the one inherited: a Low thread started by a
    // Critical one does not end at Normal.
    Reset();
    fake_priority = 660;
    OnThread([] { assert(ApplyLevel("VkShaderCpu", 0) == 0); assert(fake_priority == 740); });
    // Mirrored ladder for a console that orders priorities the POSIX way.
    Reset();
    setenv("EDEN_PS5_PRIO_LADDER", "-1", 1);
    OnThread([] { ApplyLevel("CPUCore_0", 4); assert(fake_priority == 740); });
    // Override by name, ladder off.
    Reset();
    unsetenv("EDEN_PS5_PRIO_LADDER");
    setenv("EDEN_PS5_PRIO", "AudioManager=-33", 1);
    OnThread([] { ApplyLevel("AudioManager", 1); assert(fake_priority == 667); });
    OnThread([] { ApplyLevel("TimeWorker", 0); });
    assert(fake_priority == 667 && sets == 1);
    unsetenv("EDEN_PS5_PRIO");
    // A refused value: the error comes back and the thread keeps its priority.
    Reset();
    setenv("EDEN_PS5_PRIO_LADDER", "1", 1);
    refuse = EPERM;
    OnThread([] { assert(ApplyLevel("refused", 4) == EPERM); });
    assert(fake_priority == 700);
    // Nothing read, nothing set.
    Reset();
    get_error = ESRCH;
    OnThread([] { assert(ApplyLevel("unread", 2) == ESRCH); });
    assert(sets == 0);
    unsetenv("EDEN_PS5_PRIO_LADDER");
    // EDEN_NX2_VDEC_AHEAD: default 2, clamped to 1..8.
    assert(Owner::DecodedAheadFrom(nullptr) == 2 && Owner::DecodedAheadFrom("") == 2);
    assert(Owner::DecodedAheadFrom("6") == 6 && Owner::DecodedAheadFrom("0") == 1);
    assert(Owner::DecodedAheadFrom("99") == 8 && Owner::DecodedAheadFrom("-3") == 1);
    assert(Owner::DecodedAheadFrom("x") == 2);
    // EDEN_NX2_VDEC_FRAME_DELAY: unset leaves dav1d's choice; otherwise 0..256.
    assert(FrameDelayFrom(nullptr) == std::nullopt && FrameDelayFrom("") == std::nullopt);
    assert(FrameDelayFrom("x") == std::nullopt);
    assert(FrameDelayFrom("2") == 2 && FrameDelayFrom("0") == 0 && FrameDelayFrom("999") == 256);
    assert(FrameDelayFrom("-4") == 0);
    return 0;
}
'''.replace('@HEADER@', str(header)).replace('@AHEAD@', ahead).replace('@DELAY@', delay)

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'priority'
    subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-x', 'c++', '-', '-o', str(exe)], input=code, text=True, check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True)
    assert run.returncode == 0, run.stderr
    lines = [l for l in run.stderr.splitlines() if l.startswith('EDEN_THREAD_PRIO ')]
    # One line per thread and change: phase 0 prints its two equal calls once.
    expected = [
        'name=p0 level=High policy=2 was=700 now=2 delta=off range=256..767 error=0',
        'name=p0b level=High policy=1 was=700 now=700 delta=off range=256..767 error=0',
        'name=audio level=High policy=1 was=700 now=680 delta=-20 range=256..767 error=0',
        'name=audio level=Low policy=1 was=680 now=740 delta=+40 range=256..767 error=0',
        'name=audio level=Normal policy=1 was=740 now=700 delta=+0 range=256..767 error=0',
        'name=nx2:vdec level=Decoder policy=1 was=700 now=720 delta=+20 range=256..767 error=0',
        'name=VkShaderCpu level=Low policy=1 was=660 now=740 delta=+40 range=256..767 error=0',
        'name=CPUCore_0 level=Critical policy=1 was=700 now=740 delta=+40 range=256..767 error=0',
        'name=AudioManager level=Normal policy=1 was=700 now=667 delta=-33 range=256..767 error=0',
        'name=TimeWorker level=Low policy=1 was=667 now=667 delta=off range=256..767 error=0',
        'name=refused level=Critical policy=1 was=700 now=700 delta=-40 range=256..767 error=1',
        'name=unread level=High policy=-1 was=-1 now=-1 delta=-20 range=-1..-1 error=3',
    ]
    assert lines == ['EDEN_THREAD_PRIO ' + e for e in expected], '\n'.join(lines)

# The callers: each only on the console, between the fork's PS5 markers.
thread_cpp = (src / 'common/thread.cpp').read_text()
branch = body_of(thread_cpp, 'void SetCurrentThreadPriority(ThreadPriority new_priority)')
assert re.search(r'#if defined\(__PROSPERO__\).*ApplyLevel\(CurrentThreadName\(\), static_cast<unsigned>\(new_priority\), legacy\)',
                 branch, re.S), 'SetCurrentThreadPriority has no console branch'
assert '#include "headless/thread_priority.h"' in thread_cpp
vdec = ps5_block_after(gsv, 'Common::SetCurrentThreadName("nx2:vdec");')
assert 'Apply("nx2:vdec", "Decoder", ::Eden::ThreadPriority::kDecoderStep)' in vdec
loop = body_of(gsv, 'void DecodeLoop()')
assert 'DecodedAheadFrom(std::getenv("EDEN_NX2_VDEC_AHEAD"))' in loop and 'MaxDecodedAhead' not in gsv
# AudioManager and audio never set a priority before #116: switches off, they only log (no
# fallback, so no legacy pthread_setschedparam call), as nx2:vdec.
high_no_fallback = re.compile(r'::Eden::ThreadPriority::Apply\(Common::CurrentThreadName\(\), "High",\s*'
                              r'::Eden::ThreadPriority::kLevelSteps\[2\]\);')
for path, anchor in (('audio_core/audio_manager.cpp', 'SetCurrentThreadName("AudioManager");'),
                     ('core/hle/service/audio/audio.cpp', 'void LoopProcess(Core::System& system) {')):
    text = (src / path).read_text()
    block = ps5_block_after(text, anchor)
    assert high_no_fallback.search(block), f'{path}: no High Apply without fallback'
    assert 'SetCurrentThreadPriority' not in block and 'legacy' not in block, f'{path}: passes a fallback'
    assert '#include "headless/thread_priority.h"' in text, path
assert 'FrameDelayFrom(std::getenv("EDEN_NX2_VDEC_FRAME_DELAY"))' in decoder
assert re.search(r'av_opt_set_int\(context->priv_data, "max_frame_delay"', decoder)
docs = (root / 'docs/OOT-MEMORY.md').read_text()
for switch in ('EDEN_PS5_PRIO_LADDER', 'EDEN_PS5_PRIO=', 'EDEN_NX2_VDEC_AHEAD', 'EDEN_NX2_VDEC_FRAME_DELAY', 'EDEN_THREAD_PRIO'):
    assert switch in docs, f'docs/OOT-MEMORY.md does not name {switch}'
print('Thread priority: PASS parser, ladder and mirror, one base per process, the old call by default, override by name, phase 0 unchanged, refused and '
      'unread priorities, one line per change, decode-ahead and frame-delay parsers, console-only callers, docs')
