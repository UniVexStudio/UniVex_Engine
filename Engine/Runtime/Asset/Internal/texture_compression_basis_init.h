// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

namespace AE::Asset::Detail {

/// Initializes Basis exactly once across encoder and transcoder call sites. On desktop, the
/// encoder's initializer also initializes the transcoder; mobile builds initialize only the
/// smaller transcoder library.
[[nodiscard]] bool EnsureBasisUniversalInitialized() noexcept;

} // namespace AE::Asset::Detail
