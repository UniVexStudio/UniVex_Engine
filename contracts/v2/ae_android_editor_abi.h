// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

// Shared C ABI between Afterlight Hub (libae_hub.so) and the dynamically loaded Android Engine
// Editor library (ae_editor inside afterlight-engine-*-android-<abi>.aepackage).
//
// Both repositories carry an identical copy of this header under contracts/v2/.

#include <stdint.h>

struct android_app;

#ifdef __cplusplus
extern "C" {
#endif

#define AE_ANDROID_EDITOR_ABI_VERSION 2U
#define AE_ANDROID_EDITOR_ENTRY_SYMBOL "AeEditorRun"
#define AE_ANDROID_EDITOR_ABI_VERSION_SYMBOL "AeEditorAbiVersion"

// Legacy v1 symbol names kept so Afterlight Hub can still open older installed v1 engine packages.
#define AE_ANDROID_EDITOR_ABI_VERSION_V1 1U
#define AE_ANDROID_EDITOR_ENTRY_SYMBOL_V1 "AeEditorRunAE"
#define AE_ANDROID_EDITOR_ABI_VERSION_SYMBOL_V1 "AeEditorAbiVersionAE"

/// Mandatory C entry point exported by the Android editor library.
/// Runs the editor on `app`'s NativeActivity using argv[0] as the path to the loaded editor
/// library and argv[1..argc-1] as desktop-compatible CLI options, returning the editor exit code.
typedef int (*AeEditorRunFn)(struct android_app* app, int argc, char** argv);

/// Optional ABI version probe. When exported, must return AE_ANDROID_EDITOR_ABI_VERSION.
typedef uint32_t (*AeEditorAbiVersionFn)(void);

#ifdef __cplusplus
}
#endif
