// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include "logging_macros.h"
#include "platform.h"

/// AE_ASSERT(cond) checks a debug-time invariant — a condition that
/// indicates a programming error if false, never an expected runtime
/// condition from external input (use AE_ERROR + a real error-handling
/// path for those instead).
///
/// Debug builds (AE_DEBUG == 1): if `cond` is false, logs a Fatal message
/// naming the failed expression and call site via AE_FATAL (which is
/// guaranteed to flush every sink before returning), then calls
/// AE_DEBUG_BREAK() to halt execution at the failure point.
///
/// Release builds (AE_DEBUG == 0): expands to a warning-clean no-op that
/// evaluates only the *type* of `cond` (via sizeof), never its value, so
/// asserted expressions are never executed in release builds and call sites
/// never need `#if AE_DEBUG` guards to avoid an unused-value warning.
#if AE_DEBUG
#define AE_ASSERT(cond)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            AE_FATAL("Assertion failed: {}", #cond);      \
            AE_DEBUG_BREAK();                             \
        }                                                  \
    } while (false)
#else
#define AE_ASSERT(cond) \
    do {                 \
        (void)sizeof(cond); \
    } while (false)
#endif
