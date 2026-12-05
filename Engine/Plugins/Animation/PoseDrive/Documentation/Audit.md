# PoseDrive: audit of the Afterlight repository (planning only, no implementation)

Copyright (c) 2026 Westward Studio. Status: DRAFT for review. Nothing in this folder is built; no engine file was changed.
Audit baseline: `master` at `20fc0b1`. Everything below was read from source; nothing was compiled or run yet (section 8 lists what is unverified).

---

## 1. Architecture assessment

### 1.1 Facts that shape the design

| # | Finding | Evidence | Consequence |
|---|---|---|---|
| F1 | There are **two graph models and they DO have converters** (the comment at the top of `pose_graph.h` saying "Nothing converts between them yet" is stale). | `Runtime/Objects/Animation/Expose/animation_pose_bridge.h` has `ConvertCorePoseGraphToAnimationGraph`, `ConvertCoreStateMachineToAnimationGraph`, `ConvertAnimationGraphToCorePoseGraph`. | The authored `AnimationGraphComponent` is canonical. PoseDrive nodes extend it; no new converter family is needed, only extension of the existing bridge. |
| F2 | The authored graph already has 19 node kinds: Clip, Blend2, BlendSpace1D/2D, Additive, OneShot, TimeScale, StateMachine, Select, LayeredBlend, TimeSeek, Slot (montage), TwoBoneIK, ModifyBone, LookAt, BlendByBool, SavePose/UsePose. Evaluation (`StepSkeletalAnimationGraph`) already does root motion, inertialization, crossfade and event firing. | `animation_graph_component.h`, `animation_graph.h` | Pose Blend, Output Pose, State Machine, Blend, Conditional (BlendByBool/Select), IK and Pose Cache (SavePose/UsePose) **exist**. PoseDrive must not rebuild them. |
| F3 | `AnimationGraphNodeKind` is a closed `uint8_t` enum, max 256 nodes per graph. A native plugin cannot add enum values. | same | PoseDrive nodes need ONE generic engine node kind ("external node": plugin node id + typed parameter bag + inputs) evaluated through a plugin-registered service. That is a small, general engine seam, not a PoseDrive special case. |
| F4 | Native plugin ABI v2 gives a plugin only: `logMessage`, `allocate/deallocate`, `registerService/findService`, `monotonicTimeNs`. | `Plugins/Expose/native_plugin_host.h` | The service table (`registerService/findService`) is the intended extension mechanism. The engine must publish services (physics queries, graph-node host, editor panel host, asset access); PoseDrive publishes services (graph node evaluators, database access). No ABI bump needed. |
| F5 | `EditorPanelExtension` is only `{panelId, title}`. There is no draw callback, no PRISM hand-off. `EditorExtensionRegistry` is a plain registry. | `Editor/EditorCore/Expose/editor_tooling_services.h` | A plugin cannot yet put a working panel on screen. The editor needs a real panel-host seam (see 3, "Missing systems"). The existing graph editor (`EditorAnimGraphPanel`) is an editor-internal class, a `friend` of `Editor`; a plugin cannot link into it. |
| F6 | Runtime plugin discovery is **one level**: `<enginePluginsDirectory>/<name>/plugin.json` + a shared library per platform. `category` ("Animation") already groups plugins in the Plugins window. | `plugin_manager.h`, `engine_core.cpp:1240` | The **deployed** layout is `Plugins/PoseDrive/plugin.json`. The **source** tree can be `Engine/Plugins/Animation/PoseDrive/` (category folder) if packaging flattens it. |
| F7 | **Build hazard:** AEBT assigns to a module every `.cpp` under its directory (excluding `Tests`) and every `Expose`/`Internal` folder found by `rglob`. `Engine/Plugins` is the `Plugins` module; `Engine/Runtime/Animation` is the `Animation` module. | `Tools/AEBT/aebt.py` lines ~311-345 | Placing PoseDrive under either directory makes the parent module **swallow all PoseDrive sources and include paths**. AEBT needs a rule: a directory holding its own `*.Build.cs` is a separate module and is pruned from its parent's walk. Needs a test in `Tools/test_aebt.py`. |
| F8 | Rust: one `no_std` static lib (`ae_rust`), plain C ABI, `panic=abort`, vendored deps only, "safety, not speed". C++ owns every buffer; status-code returns. | `Engine/Rust/README.md`, `CONTRIBUTING.md` 2b | Decision made: separate crate. It keeps the C-ABI rules (plain data, C++-owned buffers, status codes, abi version, vendored deps) and may use `std`. |
| F9 | The engine has ONE humanoid skeleton (162 bones, A-pose, metres, +Y up, +Z forward) and "conforming" retargets models/clips onto it. `AnimationClipAsset` carries a `conformed` flag, rest skeleton, root-motion-capable bone tracks and events. | `Runtime/Retarget/README.md`, `Runtime/Asset/Expose/animation_clip_asset.h` | Humanoid-only (confirmed by you) is cheap: feature extraction can use bone *roles* resolved from the humanoid's names via Retarget, not per-clip name mappings. Reject non-conformed clips at database build. |
| F10 | Physics gives raycast, sphere/box/capsule cast, `CharacterController`, `CharacterWorldQuery`. Box/unknown targets are **conservative world AABBs**, not exact oriented shapes. Navigation's bake already measures slope, headroom and ground by raycasts. | `shape_cast_system.h`, `character_world_query.h`, `Navigation/README.md` | Environment analysis = a probe layer over `IRaycastSystem`/cast APIs (reuse). Rotated obstacles will be measured conservatively; that limit must be documented and tested, not hidden. |
| F11 | Engine has `Threading` and `Scheduling` modules under `Runtime/Core`. | directory listing | Rust-owned threads next to the engine scheduler risks oversubscription. Open design question (section 8). |
| F12 | Tests are GoogleTest in `AETests`, wired by `Engine/Tests/CoreTests.Build.cs` (`ExtraSourceDirectories`, module list). Plugin fixture libs are compiled by a hardcoded block in `aebt.py` (~line 640). `Tools/performance/` has frame report and process measurement scripts. | files above | PoseDrive tests join `AETests`; benchmarks reuse `Tools/performance`. A real plugin library build needs an AEBT target for plugin shared libs (today only fixtures are built, with raw `g++`). |
| F13 | `editor_plugins_window_tests.cpp` already uses a fixture named "Motion Matching" (`ae.motion`, category Animation). There is no motion-matching code in the repo. | grep over repo | No existing implementation to reuse or conflict with. Grep for pose search, motion matching, vault, mantle, traversal, ledge, takedown, climb found nothing animation-related (only unrelated asset/IK hits). |

### 1.2 Target architecture

```
Engine/Plugins/Animation/PoseDrive/           (source tree; deployed as Plugins/PoseDrive/)
  plugin.json                                  id "ae.posedrive", category "Animation"
  PoseDrive.Build.cs                           shared-library module (own AEBT module, pruned from "Plugins")
  Source/Runtime/...  Source/Editor/...        as in the brief, adapted
  Rust/posedrive_core/                         separate std crate, C ABI, zero fetched deps
  Tests/  Benchmarks/  Documentation/
```

Layers (arrows are "may depend on"):

```
Editors/Viewports (PRISM) -> Runtime services <- Graph node evaluators -> Engine graph seam
Runtime services -> { Rust core (batch FFI) , Physics query service , Asset service }
Rust core -> nothing (pure data in, pure data out)
```

Principles: (1) PoseDrive asks the engine, the engine does not know PoseDrive; (2) hard physical constraints are filters applied before cost ranking; (3) every selection returns an explanation (accept/reject reason per candidate); (4) one batched FFI call per character per frame in the steady state; (5) the database schema (which features, which weights, which bone roles, which tags) is a data asset, never code.

---

## 2. Existing-systems reuse plan

| Need | Reuse | Do not build |
|---|---|---|
| Clip data, events, root motion | `AnimationClipAsset`, `.aeanim` v3 | A second clip format (only a *cooked search database* derived from clips) |
| Skeleton / bone roles | Retarget humanoid + conforming | Name-mapping tables |
| Pose output, blends, IK, layers, slots, inertialization | `StepSkeletalAnimationGraph`, `TwoBoneIK`, `LookAt`, `LayeredBlend`, `Slot`/montage, `SavePose`/`UsePose` | Pose blend/cache/IK nodes |
| State machine, blend spaces | `StateMachine`, `BlendSpace1D/2D` nodes + editor views | A new state machine |
| Graph authoring | `AnimationGraphComponent` + `EditorAnimGraphPanel` (extend with the generic external-node kind) | A separate graph editor |
| Ground, obstacle, clearance, landing probes | `IRaycastSystem`, sphere/box/capsule cast, `CharacterWorldQuery`, `CharacterController` | A private collision world |
| Slope/headroom/walkability concepts | Navigation bake logic; navmesh/paths for Path Following | A second walkability model |
| Gameplay inputs and capabilities | `Pawn`, `GameplayAttributes`, `GameplayTags`, `AbilitySystem`, `interact_requested_event` | Custom capability containers (capabilities are tags + attributes) |
| Ragdoll on interrupted takedown | `ragdoll_solver`, `ragdoll_world` | A second ragdoll |
| UI | PRISM (`Docking`, `Views`, `CurveEditor`, `Gizmo`, `EngineView`, `Profiler`), `Editor/Viewport` (orbit camera, grid, gizmo/bone overlays, studio backdrop used by Montage/Retarget previews) | Any new UI framework |
| Loading/thumbnails | `editor_loading_manager` (shared async loading) | Own loader UI |
| Distribution | Plugin manager/registry/manifest policy, `Pack` | Own loader |
| Profiling | `prism/Profiler.h`, `Tools/performance` | Own profiler |

---

## 3. Missing systems (everything PoseDrive needs that does not exist)

Engine-side seams (small, general, each with tests; these are the only engine changes, all directly in service of PoseDrive):
- **S1** AEBT: nested-module pruning + plugin shared-library target (F7, F12).
- **S2** Graph "external node" kind + service interface for evaluation, validation and editor description (F3).
- **S3** Editor panel host for plugins: extend `EditorPanelExtension` with a PRISM build/draw/tick contract and a viewport surface (F5).
- **S4** Engine-published services for plugins: physics queries, asset resolve/stream, time/animation state (F4).
- **S5** Packaging flatten rule `Animation/PoseDrive` -> `Plugins/PoseDrive` (F6).

PoseDrive-side: schema asset, database builder/annotator/validator, cooked DB format + loader, Rust core (features, indexes, search kernels, trajectory and environment analysis), search cache, async job layer, movement selector, trajectory predictor/evaluator/corrector, environment analyzer + capability model, traversal solver + clip capability annotation, interaction/takedown databases + synchronizer, graph node evaluators, nine editors and viewports, debug/explain/record-replay, tests, benchmarks.

---

## 4. Implementation roadmap (small, complete phases; each ships code + tests + integration validation + no stubs)

| Phase | Content | Exit criteria |
|---|---|---|
| 0 | S1 (AEBT nested modules, plugin lib target) + PoseDrive plugin skeleton that really loads, registers a service, and unloads cleanly | New AEBT tests; plugin load test in `AETests`; engine suite unchanged |
| 1 | Schema asset + feature extraction + cooked DB format + builder + validator (Rust core, batch FFI, C++ loader) | Round-trip and corruption tests; build of a 10k/100k/1M synthetic DB timed |
| 2 | Search: linear SIMD (AVX2/SSE/NEON + scalar), KD-tree, VP-tree, other candidates; benchmark-driven choice; result cache; incremental update; async build | Written benchmark report picks the algorithm; equivalence tests across implementations |
| 3 | S2 + Pose Database/Pose Search/Evaluation/Cache nodes; Pose Database + Pose Search editors; character preview viewport (needs S3) | Graph runs a database-driven character in a headless test and in the editor |
| 3b | Pose Database editor (asset editor opened from the level editor's asset table, same layout language and asset logo as the level/entity editors, with a refined UX): viewport + preview, clips and tags panel, schema/channels panel with build and progress, search/debug panel, and an animation-library slot that supplies the clips the database is built from. Inside the entity editor the database is chosen in a slot beside the entity name (e.g. Player) and opening it goes to the same editor; placement to be confirmed from the user's reference picture. Needs S3 (preview viewport). | Open, edit, build and preview a database from both entry points; editor tests; no regression |
| 4 | Movement system + Movement Editor; Locomotion/Speed/Direction/State nodes; trajectory prediction/evaluation/correction/path-follow + Trajectory Editor | All 15 movement categories selected from data; no clip names in code |
| 5 | Environment analysis (S4 physics service) + capability model + Environment Analysis Editor | Probe accuracy tests incl. rotated and sloped geometry, documented AABB limits |
| 6 | Traversal (vault/mantle/ledge/climb/wall/crawl/slide/gap/step/tight-space) + clip capability annotation + Traversal Editor | Feasibility filter rejects every infeasible candidate in a scenario corpus |
| 7 | Interaction (anchors, position/orientation/contact matching, paired clips) + Interaction Editor | Paired selection tests |
| 8 | Takedown (front/rear/side, sync, interruption, exit, ragdoll handoff) + Takedown Editor | Sync and interruption tests |
| 9 | Remaining graph nodes (trajectory/environment/traversal/interaction/control families), graph debugging, record/replay | Full node catalogue evaluated in integration tests |
| 10 | Hardening: CI benchmark gates, fuzzing of DB loader/FFI, documentation, platform pass (Windows/Linux/Android) | All three platforms green, gates enforced |

Order note: editors are built inside the phase of the system they edit, so every phase is demonstrable. Phase 0 and the seams (S2-S4) are the largest risk and go first.

---

## 5. Dependency map

```
P0 plugin+AEBT ─┬─> P1 DB/features ──> P2 search ──> P3 graph nodes + panel host ──┬─> P4 movement/trajectory
                │                                                                  ├─> P5 environment ──> P6 traversal
                └─> S3/S4 seams (needed by P3, P5) ───────────────────────────────>└─> P7 interaction ──> P8 takedown
P4,P6,P8 ──> P9 remaining nodes/debug ──> P10 hardening
```
External engine dependencies: Animation, Objects/Animation (graph), Asset, Retarget, Physics, Navigation (path follow), Gameplay, Scene/Component, Plugins, Prism, EditorCore, Editor/Viewport, RustBridge (conventions only), Scheduling/Threading (undecided), Pack, Tools/AEBT.

---

## 6. Testing strategy

- GoogleTest in the plugin's `Tests/`, added to `AETests` through `ExtraSourceDirectories`; Rust unit and property tests in the crate (`cargo test`).
- Per CONTRIBUTING 3: default, degenerate (NaN/inf, null, empty, out of range), capacity saturation, stale-handle cases for each module.
- Determinism: same input -> byte-identical results across scalar/AVX2/NEON paths and across thread counts.
- Equivalence: every index (KD, VP, SIMD linear) is checked against brute-force ground truth on random and adversarial data.
- Scenario corpus: obstacle layouts (heights, widths, depths, slopes, tight spaces, missing landing) with expected accept/reject reason codes, run headless.
- Integration: graph with PoseDrive nodes evaluated through `StepSkeletalAnimationGraph`; plugin load/unload; editor panel tests in the existing editor test style (including PRISM golden tests where a visual contract exists).
- Fuzzing: cooked DB loader and FFI entry points (Rust `cargo fuzz` or equivalent, verify available toolchain first).
- Regression guard: existing `AETests` and `AEPrismTests` must stay green before/after every phase.

## 7. Performance strategy

Targets below are **hypotheses to be measured, not claims.**
- Measure first: a harness (Benchmarks/) producing P50/P95/P99 search latency, throughput of candidate evaluation, DB load time, memory, FFI overhead (per-call vs batched), parallel scaling, and frame-time impact through `Tools/performance`.
- Data sizes: 10k / 100k / 1M samples; larger (e.g. 4M) if RAM allows. Rough memory model: samples x feature dimension x bytes; at 32 dims, 1M samples = 128 MB (f32), 64 MB (f16), 32 MB (u8). Mobile will need quantization and fewer dims; the schema must express per-platform feature sets.
- Techniques to evaluate, keep only what measures better: SoA aligned layout; quantized features; coarse pruning then SIMD refine; temporal coherence (search near the current index first, full search on a miss); hard-constraint filtering before expensive trajectory/environment evaluation; zero allocation on the hot path; one batched FFI call per character per frame; LOD of search rate by distance/importance.
- Index choice (KD, VP, linear SIMD, plus candidates such as a bounding-box-pruned blocked scan or product quantization) is decided by the benchmark report; curse of dimensionality makes a KD-tree a likely loser at 30+ dims, but that is a hypothesis.
- CI gate: regression threshold on P99 and memory per benchmark; results published as artifacts.

---

## 8. Integration risks and unverified items

Risks: (R1) AEBT change touches shared build tooling, so it needs its own tests and a check that every existing module still resolves identically. (R2) The external graph node kind changes serialization of authored graphs; needs versioning and a load test with old assets. (R3) Editor panel-host seam touches `EditorCore`; keep it additive. (R4) Rust threads vs engine scheduler. (R5) Physics AABB conservatism limits clearance accuracy on rotated geometry. (R6) Android: NEON path, memory limits, `dlopen` plugin loading, Rust target availability. (R7) Plugin hot unload while a scope is open is blocked by design; PoseDrive must hold scopes correctly. (R8) First-person: no first-person arms rig support found in the engine; needs a decision.

Not yet verified (no build run, files only skimmed): `Scheduling`/`Threading` API; exact PRISM panel/dock lifecycle and `EngineView` hosting for an external panel; how `Pack` handles plugin libraries; Android plugin loading path; contents of `Tools/performance` workloads; the current baseline of `AETests` and `AEPrismTests` on this machine; whether Rust toolchain and targets are installed here.

## 9. Phase 3 status (runtime)

Done: seam S2 (an External graph node kind with a plugin registry; the engine plays the chosen clip, so root motion, events, conform and fades are reused) and the `posedrive.pose_search` node with its `PoseDatabaseLibrary`. The node covers the roadmap's Pose Database, Pose Search, Evaluation and Cache nodes as one data-driven node: the database is named in the node's settings, the query is built from bound graph parameters, tag filters and thresholds are settings, and `SearchCache` is the cache. Every decision has a reason code and an explanation (`Explain()`).

Exit criterion (headless): met by `PoseSearchNodeTest` (a graph with a database-driven character picks, holds and switches clips as its movement parameter changes).

Not done in this phase: the Pose Database / Pose Search editors and the preview viewport (editors deferred), and temporal-coherence search (Phase 4). A node's settings are read when its instance is created, so editing them needs the graph reloaded.

## 10. Phase 3b (planned, not started)

The Pose Database editor and its entry points. Specified from the user's reference picture (the editor's top-left: the menu bar with a document tab row under it, the first tab being "Main" with a small asset icon).

**Where it opens**
- From the level editor's asset table: a Pose Database asset opens in its own editor window (its own OS window), with the level editor's layout language and the asset's own logo.
- From inside an entity (entity editor, where the entity's Pose Database slot sits beside the entity name, e.g. Player): the database opens as another tab in the document tab row next to "Main". It is a shortcut: one click moves between the entity and its database, with no extra window.

**Tab row behaviour**
- Each tab shows the asset icon and name, and has an X to close it.
- When the tabs no longer fit, the row shows `<` and `>` scroll arrows (and a way to reach a hidden tab).
- Switching to a database tab changes the whole workspace: panels, toolbar and settings become the database editor's; switching back to "Main" restores the entity's.
- The same behaviour applies to every Pose Database opened this way, one tab per database.

**Viewport**
- A preview viewport in the database editor with a mesh floor (a ground grid, as in a typical preview scene), the preview character, playback of the selected clip, and an overlay of the query and the matched pose. Needs S3 (preview viewport). The viewport toolbar is the one the level editor already has (select/move/rotate/scale, snapping, Perspective, Lit, Preview).

**Panels**: clips + tags, schema/channels (build, progress, cancel), search/debug (query, top-k, costs, reason), and the animation-library slot that supplies the clips the database is built from.

**Exit criteria**: open, edit, build and preview a database from both entry points; tab open/close/overflow/switch behaviour covered by editor tests; no regression.

**Audit of the editor (done at the start of 3b)**
- Every asset editor already follows one pattern: a window class (`EditorAnimationLibraryWindow`, Retarget, Montage, VFX) with the shared chrome (`BuildEditorHeader`: logo box, menus, `DocumentTab`, drag strips). The entity editor is the same with a viewport (`EditorViewports::entity`), a Components tree and Details. `DocumentTab` is a single tab per window today, so the multi-tab row is new.
- The Asset Table's types (`ItemType`, its icon, label and tint switches, the Add menu, `OpenEntry`) and the content catalogue are closed engine code: a plugin cannot add an asset type or an editor yet. That is the seam S3 (see section 3): a general editor extension registry that lets a plugin register an asset type (extension, label, icon, "Add" entry, open handler) and a window, without EditorCore knowing PoseDrive.
- The asset type registry is a static table, so `.aeposedb` is a new engine `AssetKind::PoseDatabase` (like `.aefx` was).

**Slices** (each commits with tests; the exit criteria above close at 3b.6)
1. 3b.1 Asset: `.aeposedb` (`PoseDatabaseAsset`: animation library GUID, schema text, per-clip rules, quantization, index) with registry, cooker dependency check and tests. *Done.*
2. 3b.2 S3: editor extension registry in EditorCore (asset type, Add entry, open handler, window host) with tests; the Asset Table, Add menu and double click use it.
3. 3b.3 PoseDrive editor module: the window and panels (clips + tags, schema/channels, build with progress and cancel, search/debug, animation-library slot).
4. 3b.4 Preview viewport with the ground mesh floor, preview character, clip playback and the query/match overlay.
5. 3b.5 Multi-tab document row (X, `<` `>` overflow, switch swaps the workspace) and the entity editor's database slot beside the entity name; opening it adds the tab.
6. 3b.6 Screenshots of both entry points and the Add menu entry beside Animation; regression run.

Open questions to settle as the slices land: how the entity's database slot is stored and serialized (audited against the entity editor's inspector code in 3b.5). Only 3b.1 is implemented so far.
