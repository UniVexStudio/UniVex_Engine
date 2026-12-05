// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "texture_compression_basis_init.h"

#include <mutex>

#ifndef AE_HAS_BASIS_ENCODER
#define AE_HAS_BASIS_ENCODER 0
#endif

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wdeprecated-enum-enum-conversion"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#if AE_HAS_BASIS_ENCODER
#include "basisu_comp.h"
#else
#include "basisu_transcoder.h"
#endif
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace AE::Asset::Detail {

bool EnsureBasisUniversalInitialized() noexcept {
    static std::once_flag initializationFlag;
    static bool initialized = false;

    try {
        std::call_once(initializationFlag, [] {
#if AE_HAS_BASIS_ENCODER
            // The Basis encoder initializer also initializes the transcoder. Using one shared
            // entry point avoids Basis's non-idempotent transcoder initializer being called
            // independently by the encode and decode paths.
            initialized = basisu::basisu_encoder_init(false);
#else
            basist::basisu_transcoder_init();
            initialized = true;
#endif
        });
    } catch (...) {
        return false;
    }

    return initialized;
}

} // namespace AE::Asset::Detail
