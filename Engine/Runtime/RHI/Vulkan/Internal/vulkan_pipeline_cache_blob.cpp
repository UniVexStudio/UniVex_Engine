// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "vulkan_pipeline_cache_blob.h"

#include <fstream>
#include <system_error>

namespace AE::Render {

std::vector<std::byte> ReadVulkanPipelineCacheBlob(const std::filesystem::path& path) {
    std::vector<std::byte> data;
    if (path.empty()) {
        return data;
    }
    std::error_code existsError;
    if (!std::filesystem::exists(path, existsError)) {
        return data;
    }
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return data;
    }
    const auto byteCount = static_cast<std::streamsize>(file.tellg());
    if (byteCount <= 0) {
        return data;
    }
    data.resize(static_cast<std::size_t>(byteCount));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(data.data()), byteCount);
    if (!file) {
        data.clear();
    }
    return data;
}

bool WriteVulkanPipelineCacheBlob(const std::filesystem::path& path, std::span<const std::byte> data) {
    if (path.empty() || data.empty()) {
        return false;
    }
    std::error_code directoryError;
    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, directoryError);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return false;
    }
    file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(file);
}

} // namespace AE::Render
