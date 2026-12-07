#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A shader whose allocation fails returns NULL instead of crashing the app.

radv_shader_create() ignores the result of radv_shader_create_uncached() and dereferences
`&shader->dbg` after it. On the console the allocation fails under swap pressure (calloc of the
shader, or the device memory for its code); *out_shader is then NULL and the write to
&shader->dbg (offset 0x3a0) is a SIGSEGV on the VkShaderDriver thread. Ocarina of Time crashed
this way twice (2026-12-06 04:00 and 2026-12-07 00:20). The deserialize path already checks
the pointer; this brings the create path in line, so the failure returns as VK_NULL_HANDLE and
Eden retries. Patches the build export, never the Mesa source checkout.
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
MARK = 'EglantinePS5 shader OOM'
relative = 'src/amd/vulkan/radv_pipeline_cache.c'
old = '''      struct radv_shader *shader;
      radv_shader_create_uncached(device, binary, false, NULL, dbg, &shader);
'''
new = '''      struct radv_shader *shader;
      radv_shader_create_uncached(device, binary, false, NULL, dbg, &shader);
      /* ''' + MARK + ''' (tools/patch-radv-shader-oom.py): under memory pressure the allocation
       * fails and *out_shader is NULL; &shader->dbg would fault. */
      if (!shader)
         return NULL;
'''
path = source / relative
text = path.read_text()
if MARK not in text:
    if text.count(old) != 1:
        raise SystemExit(f'{relative}: pinned anchor changed ({text.count(old)}x)')
    path.write_text(text.replace(old, new))
print('RADV shader OOM: a failed shader allocation returns NULL, not a crash')
