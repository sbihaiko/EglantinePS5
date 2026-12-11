# Fork delta since the December Lichii report

Survey for issue #67. Base: `origin/b29-core-update`. Date of read: 2026-12-11.

## Sources

| Source | Ref | Head sha | Read date | Commits not in base |
|---|---|---|---|---|
| Base (matched) | `origin/b29-core-update` at read, worktree HEAD | `5dd31b86702003d7c58b09a4941dadaf89a4c4a8` | 2026-12-11 | - |
| Base (tip at report time) | `origin/b29-core-update` | `da8b085e37f0b80e8502ce2d511a303b23b506b7` | 2026-12-11 | 2 commits past the matched base: `7b87a412c9`, `da8b085e37`, both heap-cap work that the matching did not read |
| Lichii (`zortos293/Lichii`) | `nx2` | `42783bc7dcb82d8d2bbcd16e8d386d820858f23d` | 2026-12-11 | 131 non-merge commits from `b29c74ea0e` to head; no merge base with the base |
| EglantinePS5 (`heydemoura/EglantinePS5`) | `main` | `75a552ff945521eb31adf34f34ccb73a003809dc` | 2026-12-11 | 2 commits after the fork point `6ad3aa6132` |
| ProsperoEden (`blackbearreloaded/ProsperoEden`) | not fetched | none | not read | 0 |

Notes:

1. The ProsperoEden repository did not resolve. `git fetch` and `gh api` both returned not found for `blackbearreloaded/ProsperoEden`. The repository may be private, renamed or moved. Its verdicts are absent.
2. The docs name no ProsperoEden commit sha. `grep -rn ProsperoEden docs` finds nine files, and none pins a sha. A pin is needed before a survey can run.
3. The base has no merge base with Lichii `nx2`. A sha range alone therefore lists 31,687 commits. The survey uses the line-match method below on the range `b29c74ea0e..42783bc7dc`, the pin named in `docs/LICHII-B29-PIN-2026-12-10.md`.
4. The worktree branch is `squad/run-20261211-133240-a56547/worktrees_child-route.router.1`, not `fix/67-fork-delta`. The branch named in the run does not exist locally. The commit lands on the branch that is checked out. The branch fix/67-fork-delta was not created, as the run requires.

## Method

1. For each commit, read the patch with `git show --unified=0`.
2. Match each added and removed line of at least 12 characters against the file of the same path under `Eglantine/`.
3. A commit whose added lines are present is already in base. A commit whose removed lines are present and whose added lines are absent is not applied.
4. Read each result with its subject. The line match is mechanical. When both the added and the removed lines match, the commit counts as already applied.
5. Verdicts follow the rules of issue #67: take, measure or skip, with one reason each.

Conflict with the earlier report: `docs/LICHII-DECEMBER.md` lists Phase 12 (`f27b5c44e1`) as missing. The line match finds 91% of its added lines in base, and 54% of its removed lines. The Phase 12 verdict is therefore measure, not take. Both readings stand until a console run decides it.

## Verdict counts

| Source | Commits | take | measure | skip |
|---|---|---|---|---|
| Lichii | 131 | 53 | 29 | 49 |
| heydemoura | 2 | 0 | 1 | 1 |
| ProsperoEden | 0 | 0 | 0 | 0 |

Takes carried by an existing card: 16 commits, on cards #37, #38, #39, #40, #55, #56, #57, #58, #59 and #60. Takes with a new issue: 37 commits, on issues #68 to #82. The tracker accepted every write. No ticket was refused.

## Measurements for the measure verdicts

Run each measurement on the console. Use the same title, the same build flags and the same session length as the base.

1. Ocarina of Time, Hyrule Field, 60 seconds, `EDEN_SWAP_TIMERS=1`. Record the drain count per second and the mean frame time in ms. Use this for the frame-rate and acquire commits (#41 and #36).
2. Mario Kart World, 60 seconds, with `EDEN_NX2_PORT_FRAMEPACING` set and unset. Record the mean frame time in ms.
3. Shader commits: run the named title for 60 seconds. Count the log lines that name the opcode. Zero lines means the commit has no effect on that title.
4. Host capability: read `shaderFloat64` from the Vulkan device features on the console. A value of `false` makes `22b0d34b62` a take.
5. Build: run the console build with `-Werror=missing-declarations`. A failure makes `61ba3810bf` a take.

The console run decides each measure verdict. Card #41 carries the measurement series.

## Per-commit verdicts

| Source | Commit | Subject | Verdict | Carrier | Reason |
|---|---|---|---|---|---|
| Lichii | `42783bc7dc` | ci: cache all 303 Windows SDL3/zstd calls and prevent rolling-image pr | skip | - | Windows SDL3 CI cache; no runtime path |
| Lichii | `4c0e80cc9a` | nextendo: disable Nextendo Network and stage What's New release notes | skip | - | Nextendo Network service; not run on this port |
| Lichii | `4942c2448c` | nx2: scope lazily-backed GPU-only 216 tile maps to Metroid Prime 4 NS2 | skip | - | Metroid Prime 4 NS2 title; not in this port's records |
| Lichii | `4c54936537` | nx2, shader: fix Metroid Prime 4 NS2 lighting, Morph Ball projector ha | skip | - | Metroid Prime 4 NS2 title; not in this port's records |
| Lichii | `02b5371fdd` | ci: cut build times across Windows, macOS, and Linux (#3358) | skip | - | CI build times for Windows, macOS and Linux |
| Lichii | `b4236598aa` | video_core, lichii: FlyHigh engine v0.15.3 and model v6s | skip | - | Lichii FlyHigh engine and model asset; Lichii product surface |
| Lichii | `12753ff766` | shader_recompiler: lower Ampere USHF.R.S32.HI and FRND.F16 RM/RP | measure | - | adds Ampere USHF and FRND lowering; 10% of added lines in base |
| Lichii | `a6a59481e3` | video_core: track sub-page native ranges and guard software blit nativ | measure | - | sub-page native ranges; fix tied to Metroid Prime 4 blit path |
| Lichii | `c6623b56ce` | video_core: fix Metroid Prime 4 NS2 hinted Maxwell GOB textures and so | skip | - | Metroid Prime 4 NS2 hinted textures and blit layout; title not run |
| Lichii | `045171e864` | nx2_gsv, host1x: restore primary decoder map on reacquire and normaliz | take | #68 | restores host1x decoder map on reacquire; fixed defect, 73% of removed lines still in base |
| Lichii | `13bd3413c5` | core, nx2: fix multi-program NUP RomFS and decoder video playback (Met | measure | - | multi-program NUP RomFS and decoder playback; no figure stated |
| Lichii | `271e852e6d` | nightly: check every 4 hours (#3352) | skip | - | nightly update checker; launcher surface |
| Lichii | `cccd567483` | qt: export and import all settings through one file (#3348) | skip | - | Qt settings export; launcher surface |
| Lichii | `cf37089d7f` | updater: hourly nightly releases, Stable/Nightly channel, in-place Lin | skip | - | updater channels; launcher surface |
| Lichii | `249c7ae772` | video_core: drain DMA write invalidations and mark page_filter before | take | #69 | drains DMA write invalidations before native layout restore; fixed race |
| Lichii | `b0f1f6eb27` | video_core/shader: address CodeRabbit review findings on RED, TEX span | measure | - | shader review fixes; no defect or figure stated in the title |
| Lichii | `3a5f60254f` | video_core: keep native GPU layout override on partial sparse/layered | take | #69 | keeps native layout override on partial writes; fixed defect |
| Lichii | `c2458e9ea6` | video_core: retire native layout override when guest writes replace GP | take | #69 | retires native layout override on guest writes; fixed defect |
| Lichii | `cdbfe85c7f` | shader: lower uniform-register FSEL (0xc08) and close self-branch afte | take | #70 | FSEL 0xc08 and self-branch after EXIT loops; fixed defect |
| Lichii | `70b294b3e4` | video_core: read hinted Maxwell GOB uploads for TotK and BotW Switch 2 | skip | - | TotK and BotW Switch 2 Editions; TotK title id absent here |
| Lichii | `f2bd3813b5` | shader_recompiler: refuse physical attribute access in tessellation st | take | #71 | refuses physical attribute access in tessellation; fixed crash path |
| Lichii | `28b573fa74` | shader: lower double ops, register SGXT and 64-bit RED, and keep five- | measure | - | adds double ops and SGXT lowering; feature gap, 8% of added lines in base |
| Lichii | `b441f4a6bd` | shader_recompiler: refuse indexed attribute stores in tessellation con | take | #71 | refuses indexed attribute stores in tessellation control; fixed defect |
| Lichii | `da098f6bc7` | shader_recompiler: keep physical stores refused in tessellation contro | take | #71 | keeps physical stores refused in tessellation control; fixed defect |
| Lichii | `2596e97ed0` | shader_recompiler: lower Ampere AL2P and physical ALD/AST | measure | - | adds Ampere AL2P and physical ALD/AST lowering; feature gap |
| Lichii | `49e4286e0f` | video_core/vulkan: track rt[0] fallback changes and scale pre-transfor | take | #72 | tracks rt[0] fallback and scales pre-transformed depth bias; fixed defect |
| Lichii | `9e41df2208` | lichii, video_core: avoid RTTI casts and propagate failed discard in p | take | #72 | propagates failed discard in present thread; fixed defect |
| Lichii | `f55e601890` | video_core/vulkan: fix rescaling push-constant invalidation and pre-tr | take | #72 | fixes rescaling push-constant invalidation; fixed defect |
| Lichii | `1683d2a88e` | video_core/vulkan: reuse FSR 3.1 resources across dynamic resolution s | skip | - | FSR 3.1 upscaler; upscaler not run on this port |
| Lichii | `26922a1ae2` | lichii/spotlight: fix Controls Map buttons hit area and Linux window d | skip | - | Lichii spotlight UI and Linux window drag; platform surface |
| Lichii | `82b0cf286f` | lichii, video_core: fix Linux X11 fullscreen crash during game startup | skip | - | Linux X11 fullscreen crash; platform not run |
| Lichii | `13bfe4c3dc` | game_list, loader: hide non-bootable NCA/NAX files and prevent launchi | skip | - | launcher hides NCA and NAX files; launcher surface |
| Lichii | `cd4b334d37` | vulkan: masked colour clears wrote depth 0 and stencil 0 into the boun | skip | - | already in base at a5887dbdd8 |
| Lichii | `ff8eab2710` | qt: game settings hid the Nextendo clock note when no catalogue is cac | skip | - | Nextendo clock note; Nextendo not run |
| Lichii | `3a1596ae75` | hid: the applet style-set restore read another aruid's NPad resource w | take | #73 | applet style-set restore takes the shared lock; fixed race |
| Lichii | `cf73fa1765` | video_core: switches read at static initialization ignored nx2_switche | take | #74 | switches read after nx2_switches.txt is applied; fixed defect |
| Lichii | `db39f5bbf6` | tests: vk_framebuffer_clear's SIZE collided with the Windows SIZE type | skip | - | test-only rename for clang-cl; no runtime path |
| Lichii | `d3b90b12f9` | host1x/h264: Exp-Golomb writer shifted by -1 for ue(0xffffffff) → size | take | #68 | Exp-Golomb writer sized in 64 bits; fixed defect |
| Lichii | `ccc0eb175e` | network, ssl: ASSERT_OR_EXECUTE(..., continue) only left the macro's d | take | #74 | ASSERT_OR_EXECUTE skips the entry; fixed defect |
| Lichii | `b9315bb727` | vulkan: masked clears used single-sample pipelines in MSAA passes → ma | skip | - | already in base; base sha not identified by this check |
| Lichii | `26a70b2570` | vulkan: masked colour clears drew to slot 0 with one blend attachment | skip | - | already in base at fde97f411a |
| Lichii | `77133445d7` | vulkan: in-pass colour clears named the packed attachment, not the gue | skip | - | already in base; base sha not identified by this check |
| Lichii | `ce537239d5` | vulkan: one typeless storage view served every texture type → keep one | take | #72 | keeps one typeless storage view per texture type; fixed defect |
| Lichii | `0b02fec82b` | texture_cache: hinted Xenoblade colour cube arrays skipped the GPU-wri | skip | - | hinted Xenoblade cube arrays; title not run |
| Lichii | `e08c0b3120` | puller: the acquire drain valve counted from before the drain and fenc | take | #75 | acquire drain valve counts from after the drain; fixed defect |
| Lichii | `841742ae61` | qt: a click on a dialog's card makes it follow the pointer until the n | skip | - | Qt dialog drag; launcher surface |
| Lichii | `5860d28237` | qt: RCAS sharpness − raises and + lowers the value → step a reversed s | skip | - | Qt RCAS slider; launcher surface |
| Lichii | `fa4e983315` | core: an unsupported title kept the Nextendo Normal clock in the guest | skip | - | Nextendo clock; Nextendo not run |
| Lichii | `043061d972` | core: an expired Nextendo catalogue cache unlocked every Switch 1 titl | skip | - | Nextendo catalogue cache; Nextendo not run |
| Lichii | `b5f0261454` | shader: ATOM and RED INC/DEC on 32-bit words only loaded the word → ap | take | #76 | ATOM and RED INC/DEC apply the increment; fixed defect, 19% of added lines missing |
| Lichii | `d49bff1041` | hid: an exiting applet's supported style set stayed on the controllers | take | #73 | exiting applet's style set is given back; fixed defect |
| Lichii | `617b3864a6` | vfs: CloseCachedReferenceLocked could drop the last file reference und | take | #74 | CloseCachedReferenceLocked releases the reference unlocked; fixed defect |
| Lichii | `37d0ad6018` | fs: DeleteDirectory on a non-empty directory returned ResultUnknown → | take | #74 | DeleteDirectory returns DirectoryNotEmpty; fixed defect |
| Lichii | `84203a8b9a` | qt: game settings say Nextendo overrides the clocks of titles it doesn | skip | - | Nextendo clock note in Qt; Nextendo not run |
| Lichii | `311b65e272` | qt: Nextendo Profile shows the first profile after a profile is added | skip | - | Nextendo profile list in Qt; Nextendo not run |
| Lichii | `ce09a8c43d` | qt: Custom clock shows today after it is switched on while the saved o | skip | - | Qt custom clock; Nextendo clock surface not run |
| Lichii | `bc85f0b280` | tests: the Star Fox LUT evaluator failed on the clamped BFE's IR → eva | skip | - | test-only Star Fox LUT fix; no runtime path |
| Lichii | `aecbcdd70f` | spirv: shared memory was listed in the entry point interface for SPIR- | take | #76 | SPIR-V shared memory listed from 1.4 only; fixed defect |
| Lichii | `834280b1bd` | shader: HMUL2.FMZ and HFMA2.FMZ of half operands threw "Mismatching ty | take | #76 | HMUL2 and HFMA2 FMZ no longer throw; fixed defect |
| Lichii | `84d7dffd9c` | shader: I2F.F16 of a negated signed integer threw "Invalid type F16" → | take | #76 | I2F.F16 of a negated value lowers; fixed defect |
| Lichii | `22b0d34b62` | shader: DMNMX failed to translate on hosts without float64 → lower FPM | measure | - | DMNMX lowering for hosts without float64; decider is the console's shaderFloat64 feature flag |
| Lichii | `6ef50b193f` | spirv: TXQ levels of a multisampled texture emitted OpImageQueryLevels | take | #76 | TXQ on multisampled images returns 1; fixed defect |
| Lichii | `87eb87c4dd` | shader: BFI inserted fields that run past bit 31 → clamp the length to | take | #76 | BFI clamps the field to the word; fixed defect |
| Lichii | `5aa64a111c` | shader: BFE passed fields past bit 31 to SPIR-V as is → clamp the fiel | take | #76 | BFE clamps the field to the word; fixed defect |
| Lichii | `00e4e74209` | shader: SHF.W of a 64-bit value masked its shift with 62 → mask with 6 | take | #76 | SHF.W masks its shift with 63; fixed defect |
| Lichii | `71305b086c` | gpu_split: GPUBack's raise of "played" skipped the store-load fence → | take | #37 | fences before GPUBack reads GPURender's count; fixed race on the split |
| Lichii | `5a410d3c88` | gpu_split: render follower read-ahead stamps survived a stop and flagg | take | #77 | render follower stamps reset on stop; fixed defect; may match #61 |
| Lichii | `faafd6d700` | fix(vulkan): avoid mutating vertex repack mask on GPUBack before lendi | take | #40 | vertex repack mask computed read-only before lend; fixed defect |
| Lichii | `c8aa9e0a82` | core/memory: preserve armed read traps across rasterizer uncache/recac | take | #78 | keeps armed read traps across uncache and recache; fixed defect |
| Lichii | `3c46311fd0` | video_core: prevent GuardPendingPayload AB/BA deadlock under buffer_ca | take | #78 | removes AB/BA deadlock under buffer_cache.mutex; fixed defect |
| Lichii | `6fd277e6b3` | video_core: guard back-thread guest reads against posted PayloadWrite | take | #78 | guards back-thread reads against posted PayloadWrite; fixed defect |
| Lichii | `a4346bf5fa` | video_core: fix unlend cache, deferred uniform lifetime, and async com | take | #40 | fixes unlend cache, deferred uniform lifetime and async composite; fixed defect |
| Lichii | `b5ea56eae8` | xc3: fix Switch 2 Edition NUP boot, GOB layout, deferred lookup, and z | skip | - | Xenoblade 3 Switch 2 Edition boot; title not run |
| Lichii | `e0d3963449` | texture_cache: give hinted cube arrays the Maxwell GOB order (#2807) | take | #79 | hinted cube arrays use the Maxwell GOB order; fixed layout defect |
| Lichii | `b2d148b0c6` | nx2: follow a one-image movie client that gives its own frame back (#3 | skip | - | Xbox movie client; not a Switch title |
| Lichii | `91733a4bc8` | nup: preserve indexed Switch 2 Edition programs and mount their upgrad | measure | - | indexed Switch 2 Edition programs; decider is one NS2E title booting to first frame on the console |
| Lichii | `c711f401d6` | nx2:vi2: pace TotK NS2E by its buffers' release fences (60 fps) (#2975 | skip | - | TotK pacing; TotK title id absent here |
| Lichii | `d8a3457bda` | texture_cache: honor Maxwell GOB order for TotK Switch 2 Edition BCn a | skip | - | TotK textures; TotK title id absent here |
| Lichii | `1fcb83b331` | video_core: preserve VertexBuffers and VertexInput dirty flags across | take | #39 | keeps VertexBuffers and VertexInput dirty flags; fixed defect |
| Lichii | `bfa3287233` | video_core: fix OoT volumetric fog corruption and GPURender read races | take | #39 | fixes OoT volumetric fog corruption and read races; fixed defect |
| Lichii | `cc549b0d15` | video_core: push OoT Hyrule Field to 60 FPS across Front, GPUBack, and | take | #38 | OoT Hyrule Field to 60 FPS; Lichii states 48.22 to 60.04 FPS on its host |
| Lichii | `9036e753e3` | qt: put Wait per frame back beside its mode in global and game setting | skip | - | Qt Wait per frame; launcher surface |
| Lichii | `cf46367f37` | video_core, tests: fix nx2 CI after #3229 (GCC range-loop-construct, n | take | #37 | build fix that #3229 needs; GCC range-loop and native tail |
| Lichii | `05c43ff125` | video_core: cut GPUBack per-draw overhead and front/back acquire drain | take | #37 | cuts GPUBack per-draw cost; Lichii states 36.92 to 39.37 FPS |
| Lichii | `53e049bf50` | video_core: optimize GPUBack, buffer cache, pipeline configure, and GP | take | #37 | GPUBack and split sync backbone; Lichii states 44.10 to 48.35 FPS |
| Lichii | `b04bdf269e` | video_core, common: enable render_thread by default and dedicate a cor | measure | #36 | render thread default; decider is OoT frame ms with the render thread on and off |
| Lichii | `6e429eb4c3` | video_core, common: optimize GPUBack for Hyrule Field and remove Nexte | measure | #38 | GPUBack for Hyrule Field; Nextendo half excluded; decider is OoT frame ms |
| Lichii | `0f13dd08c9` | video_core, core: fix OoT Water Temple GPU spikes and optimize split/k | take | #80 | fixes OoT Water Temple GPU spikes; fixed defect |
| Lichii | `3378aa4db1` | lichii: archive What's New for builds 596 and 457 (#3201) | skip | - | What's New archive; Lichii release notes |
| Lichii | `bacd3eeb4b` | Revert Channel and Basic home screens before release (#3198) | skip | - | Channel home screen; already in base state, the Channel surface is absent |
| Lichii | `12d3d766b5` | video_core: fix OoT black water, acquire drain storm, and back quiet w | measure | #41 | acquire half is in base as f634d8dc; RequestBackQuiet half decided by drain count |
| Lichii | `c65b81b44c` | lichii: stage highlights for the next public release (#3195) | skip | - | highlights for release notes; no runtime path |
| Lichii | `c0152980c9` | dynarmic: don't retire an LSE atomic whose exclusive store failed with | take | #81 | LSE atomic kept when exclusive store fails with halt pending; fixed defect |
| Lichii | `ce00950e5a` | Fix macOS release build errors (#3189) | skip | - | macOS release build errors; platform not run |
| Lichii | `4d486ff1e5` | video_core: restore render follower wake ordering (#3192) | skip | - | already in base; pin doc names nx2_render_follower.h:151 |
| Lichii | `6b68edb32b` | perf(video_core): eliminate MemoryManager false sharing, add 4KiB smal | take | #60 | false sharing removed; small-page TLB; fixed defect and Lichii gain |
| Lichii | `dc90a394a5` | perf(video_core): 128-entry big-page TLB, cached fast_draw_param mask, | take | #59 | 128-entry big-page TLB and parameter mask |
| Lichii | `095fa7148b` | perf(video_core): inline GpuSplit BackLoop fast kinds, 128-entry O(1) | take | #58 | inline back-loop kinds and O(1) clean-invalidation table |
| Lichii | `2867d5cb6e` | perf(buffer_cache,texture_cache,vulkan): port PR #3166 UBO reuse, Usag | take | #57 | ports PR 3166 buffer, texture and Vulkan half |
| Lichii | `ece7ec6e7a` | perf(video_core): port PR #3166 zero-drain GpuSplit sync, inline Turin | take | #56 | ports PR 3166 zero-drain split sync |
| Lichii | `fcedd0640e` | video_core: fix the NX2 dirty-mask build and uniform frame fixture (#3 | take | #82 | fixes NX2 dirty-mask build; base carries the broken lines |
| Lichii | `8ff6f22848` | perf(common,core,dynarmic,shader_recompiler): port PR #3166 common/cor | take | #55 | ports PR 3166 common and core fast paths |
| Lichii | `b3a4dd6cf4` | perf(nx2): MKW frames_ahead=1, async composite, split TickFrame & Aren | measure | - | MKW frames ahead and async composite; decider is MKW frame ms with pacing on and off |
| Lichii | `61ba3810bf` | video_core: mark PlaceNativeQmdWrites static to fix GCC -Werror=missin | measure | - | static PlaceNativeQmdWrites; decider is a console build log with -Werror=missing-declarations |
| Lichii | `11b248d0a4` | perf(nx2): Phase 14 fix UniformStreamReuse WC BAR readback, 8 MiB foll | measure | #41 | Phase 14 follower changes; decider is OoT drain count and frame ms |
| Lichii | `91f2160c85` | perf(nx2): Phase 13 StampWrite local dedup, BufferBase lru_tick, 16-sl | measure | #41 | Phase 13 follower changes; decider is OoT drain count and frame ms |
| Lichii | `f27b5c44e1` | perf(nx2): Phase 12 GPURender DeferFlush, RenderImageCache, and redund | measure | #41 | Phase 12 follower state machine; decider is OoT drain count and frame ms |
| Lichii | `c96f32983a` | video_core: unlend FlushRegionForRead and early downloads, dynamic-awa | skip | - | already in base; 94% of added lines present |
| Lichii | `86d2f62624` | video_core: phase 10 GPUBack hot-path and zero-init emplacement optimi | measure | #41 | Phase 10 GPUBack hot path; decider is OoT frame ms |
| Lichii | `26c26cb49b` | video_core: unlend points/collision passes, in-place ring emplacement, | measure | #41 | Phase 9 unlend and ring emplacement; decider is OoT frame ms |
| Lichii | `ecf5aea372` | video_core: coalesce placed writers, unlend warm quads, non-blocking c | measure | #41 | coalesced placed writers; decider is OoT drain count |
| Lichii | `4635ba23dd` | video_core: track placed compute SSBO and DMA writer ranges to skip un | measure | #41 | placed SSBO and DMA writer ranges; decider is command-list wait count |
| Lichii | `853c49ffb8` | video_core: coalesce front CB writes, cache descriptor pages, fast RT/ | measure | #41 | front CB writes and descriptor pages; decider is OoT frame ms |
| Lichii | `e0f03ca7d8` | video_core: unlend list-owed dispatches, sparse render-view pack, filt | measure | #41 | unlend list-owed dispatches; decider is OoT frame ms |
| Lichii | `c60803467c` | core, video_core: lock-free software read traps, direct small UBO reus | measure | #41 | lock-free software read traps; decider is OoT frame ms and crash-free run |
| Lichii | `749967dc3d` | core, video_core: cut guest cached-write fences, invalidation locks, a | measure | #41 | cached-write fences and invalidation locks; decider is OoT frame ms |
| Lichii | `67adb01c58` | video_core: restore uniform keeps and post payload/channel ops on unle | take | #40 | restores uniform keeps on the unlent path; fixed defect |
| Lichii | `134cf3df4b` | video_core: cut GPUBack/GPURender CPU overhead on the NX2 follower pat | measure | #41 | GPUBack and GPURender CPU overhead; decider is OoT frame ms |
| Lichii | `199eb1d242` | vulkan: pack single-sample D24S8 readbacks on the GPU (#3119) | measure | #41 | GPU D24S8 readback packing; decider is readback time per frame |
| Lichii | `76e5dc1f06` | NAND install: install the updates and DLC an XCI or XCZ carries (#3167 | skip | - | NAND install of updates and DLC; install surface not in this port's record |
| Lichii | `dc4484f330` | audio: name the host audio client Lichii (#2469) | skip | - | host audio client name; Lichii branding |
| Lichii | `46b8243f10` | Game menu: Install update or DLC… entry; disable remove entries with n | skip | - | Qt game menu; launcher surface |
| Lichii | `9ce14daca5` | Show the booted game version across the launcher (#3155) | skip | - | booted game version in launcher; launcher surface |
| Lichii | `a809e94256` | Settings: explain Nextendo's guest clock override (#3161) | skip | - | Nextendo clock note in Qt; Nextendo not run |
| Lichii | `53b74c11a0` | acc: keep the local account ID bound to its profile (#3152) | take | #74 | keeps the local account ID bound to its profile; fixed defect |
| Lichii | `cd92133cf9` | video_core: reduce per-method work on the Maxwell3D macro front (#3151 | measure | #41 | Maxwell3D macro front work; decider is OoT frame ms |
| Lichii | `d0d1d65993` | Remove the clang-format wheel committed by mistake in #3057 (#3150) | skip | - | removes a clang-format wheel; repository hygiene |
| Lichii | `10d0446c99` | Mod Store: install every listed mod in the store (#3145) | skip | - | Mod Store; launcher surface |
| Lichii | `7e2908e8ad` | channel: fix shadowed keyboard mapping in controller assignment (#3146 | skip | - | Channel controller mapping; Channel surface not run |
| Lichii | `e05445a7df` | dynarmic: bound page expansion for oversized ranges and batch cross-pa | measure | - | bounds page expansion for oversized ranges; decider is the memory-heavy title frame time |
| Lichii | `f494b2afcd` | dynarmic: bucket BlockRangeInformation by 4 KiB page for O(1) IC IVAU | measure | #13 | dynarmic page buckets for IC IVAU; decider is the IC IVAU time in a JIT profile |
| heydemoura | `41792f931d` | Settings: Swap file, for every game or per game, with what it writes | measure | #63 | heydemoura swap-file setting; decider is the swap write time on the console with the setting on |
| heydemoura | `75a552ff94` | Merge pull request #142 from heydemoura/feature/swap-setting | skip | - | merge commit; its content is 41792f931d |

## Tickets opened for takes

Issues #68 to #82 group the takes by subsystem. Each issue names its commits. No issue closes in this survey. Card #63 carries `41792f931d`, the swap-file setting from heydemoura.

