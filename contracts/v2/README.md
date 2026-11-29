# Afterlight Hub <-> Engine Contracts (v2)

Afterlight Hub (`WestwardStudio/Afterlight_Hub`) and AfterlightEngine (`WestwardStudio/Afterlight_Engine`) are built and released from separate repositories with no git submodule between them. These four documents define the versioned v2 boundary that both repositories test and preserve:

1. [Engine Feed & `.aepackage` Contract](engine_package_contract.md) — `engine_feed.json`, release tags, `.aepackage` / `.sha256` naming, `engine.json` manifest schema, and platform archive layout.
2. [`.aeproject` & Template Contract](uvproject_contract.md) — `.aeproject` JSON schema (including `rendererProfile`), `template.json`, and `starter_scene.aestarter`.
3. [Desktop Launch Contract](desktop_launch_contract.md) — `ae_editor` CLI flags, version probing, and installation directory layout.
4. [Android In-Process Host ABI](android_host_abi.md) and [`ae_android_editor_abi.h`](ae_android_editor_abi.h) — `AeEditorRun` / `AeEditorAbiVersion` (v2) C ABI with backward-compatible v1 fallback, ELF symbol isolation, `AEActivity` JNI callbacks, and Android 14+ non-writable `.so` loading.

Breaking changes to any of these contracts require bumping the contract/schema version and updating both repositories together.
