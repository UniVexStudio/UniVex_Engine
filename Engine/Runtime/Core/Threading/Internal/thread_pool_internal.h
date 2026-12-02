// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

namespace AE::Threading {
class IThreadPool;
}

namespace AE::Threading::Detail {

/// Returns the ThreadPool currently running on this worker thread, or nullptr on non-worker threads.
[[nodiscard]] IThreadPool* CurrentWorkerThreadPool() noexcept;

} // namespace AE::Threading::Detail
