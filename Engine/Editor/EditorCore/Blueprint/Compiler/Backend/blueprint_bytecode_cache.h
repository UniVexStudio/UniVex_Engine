// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

namespace AE::Blueprint {

struct Program;

inline constexpr std::uint32_t kBlueprintBytecodeFormatVersion = 1U;

/// Serializes a compiled `Program` into `.aebpc` ("AEBC" v1) binary bytecode.
[[nodiscard]] bool SerializeBlueprintBytecode(const Program& program, std::vector<std::uint8_t>& outBytes);

/// Deserializes `.aebpc` ("AEBC" v1) binary bytecode into `outProgram` with bounds & fingerprint checks.
[[nodiscard]] bool DeserializeBlueprintBytecode(std::span<const std::uint8_t> bytes, Program& outProgram);
[[nodiscard]] bool DeserializeBlueprintBytecode(std::span<const std::uint8_t> bytes,
                                                std::shared_ptr<const Program>& outProgram);

/// In-memory and optional disk cache for compiled `.aebpc` Blueprint bytecode keyed by program/source hash.
class BlueprintBytecodeCache final {
public:
    bool Store(std::uint64_t cacheKey, const Program& program);
    [[nodiscard]] bool Load(std::uint64_t cacheKey, std::shared_ptr<const Program>& outProgram) const;
    [[nodiscard]] bool Contains(std::uint64_t cacheKey) const noexcept;
    [[nodiscard]] std::size_t Size() const noexcept;
    void Clear() noexcept;

    [[nodiscard]] bool SaveToFile(std::uint64_t cacheKey, const std::filesystem::path& filePath) const;
    [[nodiscard]] bool LoadFromFile(std::uint64_t cacheKey, const std::filesystem::path& filePath);

private:
    std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> m_entries;
};

} // namespace AE::Blueprint
