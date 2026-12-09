#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The driver robustness patches are wired in: the geometry-shader compute sinks, and a pipeline
with a shader missing failing its build instead of reading it (issue #15). So is the kick thread's
placement switch (patch-radv-kick-affinity.py), and the app defines the function it calls.

Checks that build-radv-dependencies.sh applies and stamps each, that prepare-build.sh rebuilds the
driver when a stamp is missing or stale, and, when the driver export is on this machine, that
each applies to a copy of it and that running it again changes nothing.

Not tested here, and nowhere without a console: the failure paths themselves. No test makes
radv_shader_create() return NULL and reads VK_ERROR_OUT_OF_DEVICE_MEMORY back, and no test makes
GraphicsPipeline build again after RecoverForPipelineRetry. This script reads the patched text;
pipeline_build_failure.h proves its retry count and its waits with static_assert in the build.
"""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
prepare = (root / 'tools/prepare-build.sh').read_text()
build = (root / 'tools/build-radv-dependencies.sh').read_text()
scripts = {'patch-radv-gs-compute.py': 'EDEN_GS_COMPUTE_SHA256',
           'patch-radv-pipeline-shader-null.py': 'EDEN_PIPELINE_SHADER_NULL_SHA256',
           'patch-radv-kick-affinity.py': 'EDEN_KICK_AFFINITY_SHA256'}
# The driver calls the app by a weak name: a name the app does not define is a switch that does nothing.
KICK_HOOK = 'void eden_radv_kick_place(int cpu)'
assert f'extern {KICK_HOOK} __attribute__((weak));' in (root / 'tools/patch-radv-kick-affinity.py').read_text()
assert f'extern "C" {KICK_HOOK} {{' in (root / 'headless/performance.cpp').read_text(), 'the app does not define the kick hook'

for name, stamp_name in scripts.items():
    script = root / 'tools' / name
    assert f'python3 "$root/tools/{name}"\n' in build, f'{name} is not applied'
    assert build.index(f'python3 "$root/tools/{name}"\n') < build.rindex('build-radv.sh" release'), name
    assert f'tools/{name}" --digest \\\n    > "$vulkan/.deps/native/radv-release/{stamp_name}"' in build, name
    assert f'tools/{name} --check "$radv_release/{stamp_name}"' in prepare, name
    with tempfile.TemporaryDirectory() as folder:
        stamp = Path(folder) / 'stamp'
        check = lambda tool=script: subprocess.run([sys.executable, '-B', str(tool), '--check', str(stamp)]).returncode == 0
        assert not check(), f'{name}: a missing stamp passed'
        stamp.write_bytes(subprocess.check_output([sys.executable, '-B', str(script), '--digest']))
        assert check(), f'{name}: its own stamp failed'
        changed = Path(folder) / name
        changed.write_text(script.read_text() + '\n# changed\n')
        assert not check(changed), f'{name}: a changed script passed the old stamp'

export = root.parent / 'mihawk-vulkan-review/.deps/work/radv-src/src/amd/vulkan'
if export.is_dir():
    with tempfile.TemporaryDirectory() as folder:
        tree = Path(folder) / 'radv-src'
        shutil.copytree(export, tree / 'src/amd/vulkan')
        for name in scripts:
            subprocess.run([sys.executable, '-B', str(root / 'tools' / name), str(tree)], check=True,
                           stdout=subprocess.DEVNULL)
        before = {p: p.read_bytes() for p in tree.rglob('*') if p.is_file()}
        for name in scripts:
            subprocess.run([sys.executable, '-B', str(root / 'tools' / name), str(tree)], check=True,
                           stdout=subprocess.DEVNULL)
        assert before == {p: p.read_bytes() for p in tree.rglob('*') if p.is_file()}, 'patches are not idempotent'
        vulkan = tree / 'src/amd/vulkan'
        assert 'const uint64_t null_sink = radv_gs_compute_upload' in (vulkan / 'radv_cmd_buffer.c').read_text()
        assert 'block->ro_sink;\n      p->count_buffer' in (vulkan / 'cl/radv_gs_compute.cl').read_text()
        # Issue #15: no path hands a pipeline on with a shader missing.
        graphics = (vulkan / 'radv_pipeline_graphics.c').read_text()
        assert 'if (binaries[i] && !pipeline->base.shaders[i]) {' in graphics
        created = graphics.index('radv_shader_create(device, cache, gs_compute.binaries[i], true, &gs_compute.debug[i]);')
        missing = graphics.index('if (!pipeline->base.gs_compute->shaders[i]) {')
        assert created < missing < graphics.index('free(gs_compute.binaries[i]);'), 'gs_compute shaders unchecked'
        assert 'result = VK_ERROR_OUT_OF_DEVICE_MEMORY;' in graphics[missing:graphics.index('free(gs_compute.binaries[i]);')]
        assert graphics.index('!radv_get_shader(pipeline->base.shaders, MESA_SHADER_VERTEX)) {') < \
            graphics.index('   radv_pipeline_init_dynamic_state(device, pipeline, &gfx_state.vk);')
        compute = (vulkan / 'radv_pipeline_compute.c').read_text()
        assert compute.index('if (!pipeline->base.shaders[MESA_SHADER_COMPUTE]) {') < \
            compute.index('radv_pipeline_cache_insert(device, cache, &pipeline->base);')
        for text in (graphics, compute):
            assert 'if (!skip_shaders_cache) {\n      radv_pipeline_cache_insert' not in text
        # The kick thread reads its switch and calls the app before its first wait.
        platform = (vulkan / 'winsys/ps5/radv_ps5_platform.c').read_text()
        body = platform.index('radv_ps5_kick_body(void *unused)')
        assert platform.index(f'extern {KICK_HOOK} __attribute__((weak));') < body
        assert body < platform.index('getenv("EDEN_RADV_KICK_CPU")') < platform.index('eden_radv_kick_place(cpu);') < \
            platform.index('   mtx_lock(&radv_ps5_kick_lock);\n   for (;;) {')
    print('RADV robustness: wired in, stamped, applies to the export and is idempotent')
else:
    print('RADV robustness: wired in and stamped (no driver export here to apply to)')
