//                                      AE
//                                AfterlightEngine
//
// AfterlightEngine (AE) — Proprietary Game Engine
// Copyright (c) 2026 Westward Studio. All Rights Reserved.
// Unauthorized copying, modification, distribution, or use of this code
// in whole or in part is strictly prohibited without express written
// permission from Westward Studio.
// Violators will be prosecuted to the fullest extent of the law.


#pragma once

#include <cstdint>

namespace AE::Core {

/// Read-only snapshot of the current frame's timing/throughput statistics,
/// updated by EngineCore once per frame. Deliberately a plain data
/// struct so a future profiler system can consume/store it as-is.
/// Thread-safety: value type. EngineCore::GetFrameStats() returns a
/// const reference reflecting whichever frame most recently completed; no
/// synchronization is provided against a concurrently-running frame, since
/// the frame pipeline itself is single-threaded this increment.
struct FrameStats {
    /// Count of frames completed since the current Run() call started
    /// (0 before the first BeginFrame()).
    std::uint64_t frameNumber = 0;

    /// Wall-clock seconds the most recently completed frame's full
    /// BeginFrame..EndFrame pipeline took to execute.
    double frameTimeSeconds = 0.0;

    /// AE::Utilities::ITimer::GetDeltaTime() as sampled during this
    /// frame's BeginFrame().
    double deltaTimeSeconds = 0.0;

    /// AE::Utilities::ITimer::GetTotalTime() as sampled during this
    /// frame's BeginFrame().
    double totalTimeSeconds = 0.0;

    /// Exponential moving average of 1/deltaTimeSeconds, recomputed each
    /// LateUpdate(). Remains 0 until the first frame with a non-zero delta
    /// has completed LateUpdate().
    double fps = 0.0;
};

} // namespace AE::Core
