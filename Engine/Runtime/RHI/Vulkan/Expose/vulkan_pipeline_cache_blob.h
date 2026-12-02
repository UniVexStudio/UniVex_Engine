// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once
//
// Persistence for the Vulkan pipeline-cache blob. Deliberately Vulkan-free (only std::filesystem
// and bytes) so the read/write contract — the part that can corrupt a cache or fail startup — is
// unit-testable on any host, with or without a Vulkan device.

#include <cstddef>
#include <filesystem>
#include <span>
#include <vector>

namespace AE::Render {

/// Reads a persisted pipeline-cache blob. Returns an empty vector when the file is missing or
/// unreadable: an absent cache is the normal first-run case, not an error.
[[nodiscard]] std::vector<std::byte> ReadVulkanPipelineCacheBlob(const std::filesystem::path& path);

/// Writes a pipeline-cache blob, creating parent directories as needed. Returns false on any I/O
/// failure; callers treat a failed write as non-fatal (the cache is an optimisation, never required).
[[nodiscard]] bool WriteVulkanPipelineCacheBlob(const std::filesystem::path& path,
                                                std::span<const std::byte> data);

} // namespace AE::Render
