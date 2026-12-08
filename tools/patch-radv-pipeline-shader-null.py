#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A pipeline whose shader could not be made fails with an error instead of crashing the app.

radv_shader_create() returns NULL when the shader object or the memory for its code cannot be
made (patch-radv-shader-oom.py for the uncached path, vk_pipeline_cache_create_and_insert_object
for the cached one). radv_graphics_shaders_create() stores that NULL in pipeline->base.shaders[]
and radv_graphics_pipeline_compile() returns VK_SUCCESS. The next reader of the vertex shader is
radv_pipeline_init_vertex_input_state() (a pipeline with a dynamic vertex input):
vs->info.vs.use_per_attribute_vb_descs at offset 0x1c2 was a SIGSEGV on the VkShaderDriver
thread. Ocarina of Time crashed this way three times on 2026-12-07 while it built its
mesh-emulation pipelines (issue #15). radv_compute_pipeline_compile() has the same hole: its NULL
shader goes to radv_compute_pipeline_init().

Now a stage that has a binary and no shader fails the build with VK_ERROR_OUT_OF_DEVICE_MEMORY,
and such a pipeline is not put in the shaders cache. A graphics pipeline with a vertex stage and
no vertex shader, however it came to be (compiled, imported from binaries, found in the cache),
fails the same way before anything reads the shader. A geometry shader that runs as compute
(radv_gs_compute.h) has its own shaders, made by the same radv_shader_create(): one of them that
has a binary and no shader fails the build too, and that pipeline is never in the shaders cache.
Each failure writes one line to stderr with the pipeline's hash and the stage, or the index of
the geometry compute shader. Eden gets the error, asks for memory back and builds again
(GraphicsPipeline, RecoverForPipelineRetry). Patches the build export, never the Mesa checkout.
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
MARK = 'EglantinePS5 pipeline shader null'
NOTE = MARK + ' (tools/patch-radv-pipeline-shader-null.py)'

GRAPHICS = 'src/amd/vulkan/radv_pipeline_graphics.c'
COMPUTE = 'src/amd/vulkan/radv_pipeline_compute.c'
INSERT = '''   if (!skip_shaders_cache) {
      radv_pipeline_cache_insert(device, cache, &pipeline->base);
   }
'''
INSERT_CHECKED = '''   /* ''' + NOTE + ''': a pipeline with a shader missing is not cached. */
   if (!skip_shaders_cache && result == VK_SUCCESS) {
      radv_pipeline_cache_insert(device, cache, &pipeline->base);
   }
'''
CREATED = '''   radv_graphics_shaders_create(device, cache, skip_shaders_cache, pipeline->base.shaders, binaries, debug,
                                &pipeline->base.gs_copy_shader, gs_copy_binary, &gs_copy_debug);
'''
CREATED_CHECKED = CREATED + '''
   /* ''' + NOTE + ''': radv_shader_create() returns NULL when the
    * shader or the memory for its code cannot be made. The build fails; it used to return
    * VK_SUCCESS and the next reader of the shader faulted. */
   for (int i = 0; i < MESA_VULKAN_SHADER_STAGES; ++i) {
      if (binaries[i] && !pipeline->base.shaders[i]) {
         fprintf(stderr, "radv: EglantinePS5: graphics pipeline %016llx: no shader for stage %d (%u bytes)\\n",
                 (unsigned long long)pipeline->base.pipeline_hash, i, (unsigned)binaries[i]->total_size);
         result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      }
   }
   if (gs_copy_binary && !pipeline->base.gs_copy_shader) {
      fprintf(stderr, "radv: EglantinePS5: graphics pipeline %016llx: no geometry copy shader\\n",
              (unsigned long long)pipeline->base.pipeline_hash);
      result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
'''
GS_COMPUTE = '''         if (gs_compute.binaries[i] && pipeline->base.gs_compute)
            pipeline->base.gs_compute->shaders[i] =
               radv_shader_create(device, cache, gs_compute.binaries[i], true, &gs_compute.debug[i]);
         free(gs_compute.binaries[i]);
'''
GS_COMPUTE_CHECKED = '''         if (gs_compute.binaries[i] && pipeline->base.gs_compute) {
            pipeline->base.gs_compute->shaders[i] =
               radv_shader_create(device, cache, gs_compute.binaries[i], true, &gs_compute.debug[i]);
            /* ''' + NOTE + ''': the build fails when a
             * geometry compute shader could not be made; it used to return VK_SUCCESS. */
            if (!pipeline->base.gs_compute->shaders[i]) {
               fprintf(stderr, "radv: EglantinePS5: graphics pipeline %016llx: no geometry compute shader %u\\n",
                       (unsigned long long)pipeline->base.pipeline_hash, i);
               result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
         }
         free(gs_compute.binaries[i]);
'''
STATES = '''   radv_pipeline_init_multisample_state(device, pipeline, pCreateInfo, &gfx_state.vk);

   if (!radv_pipeline_has_stage(pipeline, MESA_SHADER_MESH))
      radv_pipeline_init_input_assembly_state(device, pipeline);
   radv_pipeline_init_dynamic_state(device, pipeline, &gfx_state.vk);
'''
STATES_CHECKED = '''   /* ''' + NOTE + ''': a pipeline with a vertex stage and no vertex
    * shader fails here, whichever way its shaders came (compiled, imported, cached).
    * radv_pipeline_init_vertex_input_state() reads the shader without a check. A pipeline
    * whose geometry shader runs as compute is left to its own code. */
   if ((pipeline->active_stages & VK_SHADER_STAGE_VERTEX_BIT) && !pipeline->base.gs_compute &&
       !radv_get_shader(pipeline->base.shaders, MESA_SHADER_VERTEX)) {
      fprintf(stderr, "radv: EglantinePS5: graphics pipeline %016llx: vertex stage without a shader (%s)\\n",
              (unsigned long long)pipeline->base.pipeline_hash,
              import_pipeline_binaries ? "imported binaries" : "compiled or cached");
      radv_graphics_pipeline_state_finish(device, &gfx_state);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }

''' + STATES
COMPUTE_CREATED = '''   pipeline->base.shaders[MESA_SHADER_COMPUTE] =
      radv_shader_create(device, cache, cs_binary, skip_shaders_cache, &cs_dbg);
'''
COMPUTE_CREATED_CHECKED = COMPUTE_CREATED + '''   /* ''' + NOTE + ''': the build fails when the shader could not be
    * made; radv_compute_pipeline_init() reads it without a check. */
   if (!pipeline->base.shaders[MESA_SHADER_COMPUTE]) {
      fprintf(stderr, "radv: EglantinePS5: compute pipeline %016llx: no shader\\n",
              (unsigned long long)pipeline->base.pipeline_hash);
      result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
'''
COMPUTE_STATS = '''   if (radv_can_dump_shader_stats(&device->compiler_info, cs_stage.nir)) {
'''
COMPUTE_STATS_CHECKED = '''   if (pipeline->base.shaders[MESA_SHADER_COMPUTE] && radv_can_dump_shader_stats(&device->compiler_info, cs_stage.nir)) {
'''
EDITS = {
    GRAPHICS: ((CREATED, CREATED_CHECKED), (GS_COMPUTE, GS_COMPUTE_CHECKED), (INSERT, INSERT_CHECKED),
               (STATES, STATES_CHECKED)),
    COMPUTE: ((COMPUTE_CREATED, COMPUTE_CREATED_CHECKED), (INSERT, INSERT_CHECKED),
              (COMPUTE_STATS, COMPUTE_STATS_CHECKED)),
}

changed = False
for relative, edits in EDITS.items():
    path = source / relative
    text = path.read_text()
    if MARK in text:
        continue
    for old, new in edits:
        if text.count(old) != 1:
            raise SystemExit(f'{relative}: pinned anchor changed ({text.count(old)}x): {old.splitlines()[0].strip()}')
        text = text.replace(old, new)
    path.write_text(text)
    changed = True
if changed:
    # Upstream skips the whole build while its receipt names the pinned revision: set the receipt
    # aside so the next build compiles the changed files (Ninja keeps every other object).
    provenance = source.parents[1] / 'native/radv-release/PROVENANCE.txt'
    if provenance.exists():
        provenance.replace(provenance.with_suffix('.base.txt'))
print('RADV pipeline shader null: a pipeline with a shader missing fails, it does not crash')
