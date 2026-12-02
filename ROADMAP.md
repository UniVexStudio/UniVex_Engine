# Afterlight Engine — AAA Production Roadmap & Handoff

> **Status:** Active (`feat/phase4c-rendering-pipeline` / PR `#324` against `master`)
> **Location Note:** Kept at repository root (outside `Engine/`).

---

## Locked Architectural Pillars

1. **Target Genre & Tier:** PC-first AAA 3D Action / Open-World + scalable Android mobile tier.
2. **Physics Engine:** 100% Custom C++23 Solver (`Engine/Runtime/Physics`) — zero external physics dependencies.
3. **Rendering & RHI:** Vulkan 1.3 Primary + SPIR-V Shader Pipeline + Hybrid Deferred/Forward+ (PC) & Forward+ (Android).
4. **Scripting, SDK & Rust:** Blueprint-First (bytecode cache + live debugger + AOT C++23 codegen) + Native C++ Plugin SDK + Rust (`Engine/Rust/ae_rust`) for memory-safe untrusted parsers.
5. **Multiplayer & Security:** Co-op / Dedicated Server (`AEServer`) + reliable authenticated UDP + SHA-256 / Ed25519 patches + atomic checksummed saves.
6. **Build & Policy Rules:**
   - Build with `AEBT_COMPILER_LAUNCHER=ccache AEBT_WERROR=1 ./aebt build <Target> Linux Debug`
   - Zero commercial third-party engine names in code, comments, docs, or commit messages.
   - Always pass all 4 CI policy checks before pushing:
     - `python3 Engine/Tools/check_math_boundary.py`
     - `python3 Engine/Tools/check_engine_vocabulary.py`
     - `python3 Engine/Tools/check_editor_ui_colors.py`
     - `bash Engine/Tools/check_panel_includes.sh`
     - `python3 -m unittest discover -s Engine/Tools -p 'test_compile_shaders.py'`
     - `python3 -m unittest discover -s Engine/Tools -p 'test_aebt.py'`

---

## Completed Phases

- [x] **Phase 1: Stop the Bleeding & Hardening** (PR `#323` merged into `master`)
  - Memory safety (`HeapAllocator` mutex, `AssetManager` cross-thread UAF & TOCTOU fix), archive/patch/packaging/HTTP security (`tar_gz_archive.cpp`, `patch_manager.cpp` SHA-256 + path containment, `store_packaging.cpp`, HTTP redirects/CRLF/bounds), `desktop:AE_HAS_BASIS_ENCODER=1`, CI ASan/UBSan + tool tests.
- [x] **Phase 2: Core Architecture, Multithreading & Kill `O(N^2)` Hot Loops**
  - Lock-free work-stealing `ThreadPool` + work-helping, Game/Render frame pipelining, contiguous `ArchetypeChunk`, persistent `DynamicAabbBvh` raycasts, `SceneGraph` child links, live `ProfilerCapture` + GPU timestamps, decomposed `engine_core.cpp` / `editor.cpp`.
- [x] **Phase 3: Custom C++23 Physics, Unified Animation, Lock-Free Audio & Input**
  - Contact-manifold sequential-impulse rigid-body solver, world inverse inertia tensor, angular impulse, constraints/joints, Cylinder/ConvexHull/Heightfield/TriangleMesh/Compound colliders, CCD, unified animation + foot-locking/additive masks/motion-matching foundation, lock-free `MiniaudioAudioDevice` + `AudioDsp` + Ambisonics + Ogg/Opus streaming, hardware gamepad/input mapping contexts.
- [x] **Phase 4A / 4B / 4C (Parts 1–3): Vulkan 1.3 RHI, SPIR-V Toolchain & Hybrid Deferred/Forward+ Renderer**
  - Vulkan 1.3 multi-frame-in-flight, buddy/block GPU allocator, `VkPipelineCache`, bindless descriptor indexing, compute barriers, `MultiDrawIndirect`.
  - Built-in `.glsl` shaders migrated to Vulkan UBO/SSBO layouts + `compile_shaders.py` split into 79 binary `.spv` files under `Engine/Runtime/RHI/Shader/Internal/BakedSpirv/` (with `aebt.py` prebuild `.spv -> .inc` generation).
  - GBuffer + Motion Vectors, TAA, roughness-aware compute SSR, 3D Froxel Volumetric Fog, PMREM IBL + L2 SH Probe GI, Extended PBR lobes, Physical Camera exposure.
  - CDLOD `Terrain3D`, `Water3D` surface + backdrop copy, `MeshSkinCompute` GPU skinning, `HiZDepthPyramid` conservative occluder rasterization + occlusion culling, `PlanTextureResidency`, VFX `EventOnDeath`/`EventOnCollision` sub-emitters, `RibbonRenderer` strips, and GPU indirect VFX draws.

---

## Remaining Work (Sequential Checklist)

### 1. Phase 4D — RHI/Vulkan-Capable PRISM UI, Editor Viewport & Large `.cpp` Split *(In Progress — Awaiting CI)*
- [x] Add built-in Vulkan/OpenGL `prism_ui.glsl` shader + `.spv` blobs and implement `RhiPrismGpuDevice` (`prism::GpuDevice` over `IRenderDevice`/`ICommandBuffer` + `IRenderDevice::ReadbackTextureRGBA8`) with Null/Vulkan unit tests (`rhi_prism_gpu_device_tests.cpp`).
- [x] Verify `AEBT_WERROR=1 ./aebt build AEPrismTests Linux Debug` and run `ae_prism_tests` (`13657 checks, 0 failed`).
- [x] Wire `RhiPrismGpuDevice` into `EditorHost` (`Engine/Editor/EditorCore/Internal/shell/editor_host.cpp`) via `InitializeRhi(...)` so Editor viewport compositing runs on Vulkan/RHI as well as OpenGL.
- [x] Split large `.cpp` translation units cleanly inside their module sources (`renderer_3d.cpp` + `renderer_3d_frame.cpp` + `renderer_3d_impl.h`; `vulkan_render_device.cpp` + `vulkan_render_device_resources.cpp` + `vulkan_render_device_submit.cpp` + `vulkan_render_device_impl.h`).
- [ ] Verify full `AETests` + green CI on PR `#324`.

### 2. Phase 5 — Open-World Scale, Streaming, Navigation, AI & Gameplay *(Core Systems Implemented)*
- [x] **Indexed `.aepak` Archive:** Implemented `"AEPK"` v1 binary archive (`indexed_aepak.h/.cpp`) with RLE compression, central TOC, per-entry SHA-256 verification, and O(1) path/GUID seek reads.
- [x] **World Partition Spatial Grid, HLODs & LRU Eviction:** Implemented `WorldPartitionGrid` (`world_partition_streaming.h/.cpp`) with distance-based load/HLOD residency tiers and LRU memory budget eviction (alongside `AsyncWorldStreamQueue` + `TryRebaseWorldOrigin`).
- [x] **Multi-Layer Tiled Navigation & Crowds:** Implemented `TiledNavMesh` (`tiled_navmesh.h/.cpp`) with `"AENV"` binary `.aenav` I/O, dynamic obstacle carving, off-mesh links (`Jump`/`Ladder`/`Door`), A* pathfinding, and `StepCrowdAvoidance` (RVO/ORCA reciprocal velocity avoidance).
- [x] **AAA AI & Gameplay:** Implemented `EvaluateEqsGrid` + `ShouldTickAiAgentThisFrame` (`eqs_query.h/.cpp`), hierarchical dot-prefix `GameplayTagComponent` matching (`gameplay_tags.cpp`), and `AbilitySystemComponent` (`ability_system.h/.cpp`) with tag gating, costs, cooldowns, and active duration tags.

### 3. Phase 6 — Blueprints Performance, Native C++ SDK & Rust Security Parsers
- [x] **Blueprint Production Stack:** Implemented `.aebpc` (`"AEBC"` v1) binary bytecode serialization and `BlueprintBytecodeCache` (`blueprint_bytecode_cache.h/.cpp`) with bounds/fingerprint validation (alongside `BlueprintDebugSession` and `GenerateBlueprintNativeCpp`).
- [x] **Native C++ Game & Plugin SDK:** Upgraded `NativePluginHost` contract to ABI v2 with versioned `AeEngineHostApi`, `MakeDefaultEngineHostApi`, `ValidateNativePluginHostApi`, and `NativePluginDescriptorV2` (`native_plugin_host.h/.cpp`).
- [x] **Rust (`Engine/Rust/ae_rust`) Untrusted Parsers:** Implemented memory-safe header decoders `ae_rust_parse_aepak_header`, `ae_rust_parse_png_header`, `ae_rust_parse_tar_header`, and `ae_rust_parse_net_packet_header` in `Engine/Rust/ae_rust/src/lib.rs` with C++ wrappers in `ae_rust.h`/`rust_bridge.cpp` and parity/bounds tests.

### 4. Phase 7 — Production Multiplayer (`AEServer`), MSVC/Packaging, Editor Polish & Final CI
- [ ] **Secure Reliable Co-op & Dedicated Server:** Wire `ReliablePacketWindow` into `NetworkSession`/`Rpc`/`Replicator`/`Lobby`, add handshake cookies, AEAD session encryption + anti-replay, keepalives, `AEServer` target (`Engine/Source/Targets/AEServer.Target.cs`), and Ed25519 patch signature verification.
- [ ] **Build, Packaging & CI Parity:** Add MSVC (`cl.exe`/`lld-link`) toolchain in `aebt.py`, `--cook linux` in `ae_pack`, Windows `AETests` in CI, automated 3D visual regression frames in CI, and libFuzzer targets/corpora.
- [ ] **Editor Workflow & Sample Polish:** Wire Terrain Brush (Smooth), Multi-Scene editing, Git VCS status badges, Prefab override diff/apply-back, unified `TransactionService` undo/redo, isolated PIE state, clean dead stubs, and polish `Samples/PbrShowcase` + `Samples/UIShowcase`.
- [ ] **Final Validation:** Full local `AETests` + Linux ASan/UBSan + Release build + 100% green GitHub CI.
