#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""EDEN_RADV_KICK_CPU=<cpu>: the app places the driver's kick thread on that CPU.

The PS5 winsys makes sceAgcSuspendPoint on a thread of its own, the kick thread, after each
submission (radv_ps5_kick_body). The winsys starts that thread at the first submission, without a
name, and detaches it: it never reaches the app's placement (headless/performance.cpp,
RegisterWorker) and the app has no handle to it. It keeps the CPUs of the thread that made the
first submission, whichever that was.

With the variable set, the thread reads it once as it starts, writes one line to stderr and calls
the app's eden_radv_kick_place(cpu) (headless/performance.cpp), which makes the affinity call and
writes the usual EDEN_WORKER_PLACED line (name=RadvKick). The winsys makes no affinity call of
its own: the declaration is weak, as eden_memory_recover's is (patch-radv-pieces.py), so a link
without the app leaves the thread where it starts. Unset, nothing is read again and nothing is
called. Applied after patch-radv-pipeline-shader-null.py. Patches the build export, never the
Mesa checkout.
"""
from pathlib import Path
import hashlib
import sys

root = Path(__file__).resolve().parents[1]
fingerprint = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
if sys.argv[1:2] == ['--check']:
    stamp = Path(sys.argv[2])
    raise SystemExit(0 if stamp.is_file() and stamp.read_text().strip() == fingerprint else 1)
if sys.argv[1:2] == ['--digest']:
    print(fingerprint)
    raise SystemExit(0)
source = (Path(sys.argv[1]) if len(sys.argv) > 1 else
          root.parent / 'mihawk-vulkan-review/.deps/work/radv-src')
MARK = 'EglantinePS5 kick affinity'
relative = 'src/amd/vulkan/winsys/ps5/radv_ps5_platform.c'
old = '''static int
radv_ps5_kick_body(void *unused)
{
   (void)unused;
   mtx_lock(&radv_ps5_kick_lock);
'''
new = '''/* ''' + MARK + ''' (tools/patch-radv-kick-affinity.py). The app's: puts the calling thread on
 * one CPU (EglantinePS5, absent elsewhere). */
extern void eden_radv_kick_place(int cpu) __attribute__((weak));

static int
radv_ps5_kick_body(void *unused)
{
   (void)unused;
   /* EDEN_RADV_KICK_CPU=<cpu>, read once, as this thread starts. Unset, nothing is called and
    * the thread keeps the CPUs of the thread that made the first submission. */
   {
      const char *const wanted = getenv("EDEN_RADV_KICK_CPU");
      if (wanted != NULL && wanted[0] >= '0' && wanted[0] <= '9') {
         /* Digits are read while the number is below 64, so it cannot overflow; the app refuses
          * 64 and above (EDEN_WORKER_PLACED error=22). */
         int cpu = 0;
         for (const char *digit = wanted; *digit >= '0' && *digit <= '9' && cpu < 64; digit++)
            cpu = cpu * 10 + (*digit - '0');
         if (!eden_radv_kick_place) {
            fprintf(stderr, "radv/ps5: EDEN_RADV_KICK_CPU=%d: this link has no eden_radv_kick_place, not placed\\n",
                    cpu);
         } else {
            fprintf(stderr, "radv/ps5: EDEN_RADV_KICK_CPU=%d\\n", cpu);
            eden_radv_kick_place(cpu);
         }
      }
   }
   mtx_lock(&radv_ps5_kick_lock);
'''
path = source / relative
text = path.read_text()
if MARK not in text:
    if text.count(old) != 1:
        raise SystemExit(f'{relative}: pinned anchor changed ({text.count(old)}x)')
    path.write_text(text.replace(old, new))
    # Upstream skips the whole build while its receipt names the pinned revision: set the receipt
    # aside so the next build compiles the changed file (Ninja keeps every other object).
    provenance = source.parents[1] / 'native/radv-release/PROVENANCE.txt'
    if provenance.exists():
        provenance.replace(provenance.with_suffix('.base.txt'))
print('RADV kick affinity: EDEN_RADV_KICK_CPU=<cpu> has the app place the kick thread')
