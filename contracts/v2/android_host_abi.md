# Android In-Process Host ABI Contract (v2)

Android applications do not spawn a second native GUI process. Afterlight Hub (`com.afterlight.hub`, `libae_hub.so`) runs inside `com.afterlight.app.AEActivity` (`NativeActivity`), closes its own window when the user opens a project, loads the installed engine's `ae_editor` shared library with `dlopen`, and transfers control of `android_app*` to the editor until it returns.

## 1. C Entry Point (`ae_android_editor_abi.h`)

The Engine's Android editor library (`ae_editor` inside `afterlight-engine-*-android-<abi>.aepackage`) exports:

```c
int AeEditorRun(struct android_app* app, int argc, char** argv);
uint32_t AeEditorAbiVersion(void); // returns 2U
```

- Symbol name: `"AeEditorRun"` (`AE_ANDROID_EDITOR_ENTRY_SYMBOL`).
- `argv[0]` is the absolute path to the extracted `ae_editor` library inside the installed engine directory; the editor locates `prism_assets/` and `shaders/` beside `argv[0]`.
- Remaining `argv[1..argc-1]` follow the desktop launch contract (`--project <path>`, optional `--project-registry <path>`).
- Version symbol: `uint32_t AeEditorAbiVersion(void)`. When exported, the Hub verifies it returns `AE_ANDROID_EDITOR_ABI_VERSION` (`2U`) before calling `AeEditorRun`.
- **Legacy v1 fallback:** If `AeEditorRun` is absent (older engine `.aepackage` published under ABI v1), Afterlight Hub falls back to `AeEditorRunAE` (checking optional `AeEditorAbiVersionAE() == 1U`) so existing installed engine versions keep working without breakage.
- The Hub keeps the `dlopen` handle loaded for the remainder of the process (`RTLD_NOW | RTLD_LOCAL`) and never calls `dlclose`, because editor static destructors or worker threads may outlive return.

## 2. Strict ELF Symbol Isolation

Both `libae_hub.so` (in `Afterlight_Hub`) and `ae_editor` (`libae_editor.so`, in `Afterlight_Engine`) statically link their own C++ runtime (`-static-libstdc++`), PRISM UI, and FreeType. To prevent ODR / global symbol collisions across `dlopen`:

- Compile with `-fvisibility=hidden -fvisibility-inlines-hidden`.
- Link with `-Wl,-Bsymbolic`, `-Wl,-z,max-page-size=16384` (16 KB page alignment), and a linker `--version-script` that hides all local symbols:
  - `libae_hub.so` exports only `ANativeActivity_onCreate`.
  - `ae_editor` exports only `AeEditorRun` (and optional `AeEditorAbiVersion`) plus NDK glue (`ANativeActivity_onCreate`).
- Verified in CI with `llvm-nm -D --defined-only`.

## 3. Android 14+ Safer DCL File Permissions

Before calling `dlopen` on an extracted `ae_editor` binary inside app-private storage, the Hub removes all write permission bits (mode `0555` / `0444`, non-writable by owner, group, and others). During uninstall or atomic replacement, owner write permissions are temporarily restored before deletion.

## 4. `AEActivity` Java / JNI Contract

`com.afterlight.app.AEActivity` (hosted in the Hub APK) exposes these stable fields and methods to both the Hub and the dynamically loaded Engine Editor via JNI:

- **Fields**: `safeInsetLeft`, `safeInsetTop`, `safeInsetRight`, `safeInsetBottom`, `imeInsetBottom`, `hardwareInputConnected`.
- **File & Folder Pickers (SAF)**: `pickFile()`, `takePickedFile()`, `pickFiles()`, `pickFolder()`, `takePickedPaths()`.
- **IME & Input**: `setSoftKeyboardVisible(boolean)`, `drainImeEvents()`, `getKeyCharacter(int, int, int)`.
- **Clipboard**: `getClipboardText()`, `setClipboardText(String)`.
- **Storage & Launch**: `takeLaunchProject()`, `getPublicStorageRoot()`, `getPublicDocumentsDir()`, `getPublicDownloadsDir()`, `getAppExternalDocumentsDir()`, `hasAllFilesAccess()`, `requestAllFilesAccess()`.
- **Orientation**: `android:screenOrientation="sensorLandscape"`.
- **Logcat smoke markers** (tag `AfterlightEngine`): `AE_HUB_STARTED`, `AE_HUB_RENDERED`, `AE_HUB_EDITOR_STARTED`, `AE_EDITOR_STARTED`, `AE_EDITOR_RENDERED`, `AE_EDITOR_STOPPED`, `AE_HUB_EDITOR_STOPPED`.
