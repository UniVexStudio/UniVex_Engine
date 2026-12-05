// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "patch_manager.h"

#include <algorithm>
#include <cctype>
#include <utility>

#include "hash_sha256.h"

namespace AE::Pack {
namespace {

[[nodiscard]] std::string ToLowerAscii(const std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

[[nodiscard]] bool IsSafeRelativeAssetPath(const std::filesystem::path& relativeAssetPath) {
    if (relativeAssetPath.empty() || relativeAssetPath.is_absolute() ||
        relativeAssetPath.has_root_name() || relativeAssetPath.has_root_directory()) {
        return false;
    }
    for (const std::filesystem::path& part : relativeAssetPath) {
        if (part == "..") {
            return false;
        }
    }
    const std::filesystem::path normalized = relativeAssetPath.lexically_normal();
    if (normalized.empty() || normalized == "." || normalized.is_absolute()) {
        return false;
    }
    for (const std::filesystem::path& part : normalized) {
        if (part == "..") {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsContainedWithin(const std::filesystem::path& rootDirectory,
                                     const std::filesystem::path& candidate) {
    std::error_code ec;
    const std::filesystem::path canonicalRoot = std::filesystem::weakly_canonical(rootDirectory, ec);
    if (ec || canonicalRoot.empty()) {
        return false;
    }
    const std::filesystem::path canonicalCandidate = std::filesystem::weakly_canonical(candidate, ec);
    if (ec || canonicalCandidate.empty()) {
        return false;
    }
    auto rootIt = canonicalRoot.begin();
    auto candIt = canonicalCandidate.begin();
    for (; rootIt != canonicalRoot.end(); ++rootIt, ++candIt) {
        if (candIt == canonicalCandidate.end() || *rootIt != *candIt) {
            return false;
        }
    }
    return true;
}

} // namespace

bool ComputeFileIntegrityHashHex(const std::filesystem::path& filePath,
                                    std::string& outHexDigest) {
    const std::optional<Utilities::Sha256Digest> digest = Utilities::HashFileSha256(filePath);
    if (!digest.has_value()) {
        return false;
    }
    outHexDigest = Utilities::ToHex(*digest);
    return true;
}

PatchManager::PatchManager(std::filesystem::path baseContentRoot)
    : m_baseContentRoot(std::move(baseContentRoot)) {}

void PatchManager::SetBaseContentRoot(std::filesystem::path baseContentRoot) {
    m_baseContentRoot = std::move(baseContentRoot);
}

bool PatchManager::MountPatch(MountedPatchEntry entry,
                                    const std::filesystem::path& manifestFilePath) {
    if (entry.patchId.empty() || entry.rootDirectory.empty()) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(entry.rootDirectory, ec)) {
        return false;
    }
    for (const auto& existing : m_patches) {
        if (existing.patchId == entry.patchId) {
            return false;
        }
    }
    if (!entry.expectedManifestHashHex.empty()) {
        const std::optional<Utilities::Sha256Digest> expected =
            Utilities::ParseSha256Hex(entry.expectedManifestHashHex);
        if (!expected.has_value()) {
            return false;
        }
        const std::filesystem::path checkFile =
            manifestFilePath.empty() ? (entry.rootDirectory / "patch.manifest") : manifestFilePath;
        if (manifestFilePath.empty() && !IsContainedWithin(entry.rootDirectory, checkFile)) {
            return false;
        }
        std::string actualHex;
        if (!ComputeFileIntegrityHashHex(checkFile, actualHex) ||
            actualHex != ToLowerAscii(entry.expectedManifestHashHex)) {
            return false;
        }
    }

    m_patches.push_back(std::move(entry));
    std::stable_sort(m_patches.begin(), m_patches.end(),
                     [](const MountedPatchEntry& a, const MountedPatchEntry& b) {
                         return a.priority > b.priority;
                     });
    return true;
}

bool PatchManager::RollbackPatch(const std::string_view patchId) {
    const auto it = std::find_if(m_patches.begin(), m_patches.end(),
                                 [patchId](const MountedPatchEntry& p) { return p.patchId == patchId; });
    if (it == m_patches.end()) {
        return false;
    }
    m_patches.erase(it);
    return true;
}

std::filesystem::path PatchManager::ResolvePatchedAssetPath(
    const std::filesystem::path& relativeAssetPath) const {
    if (!IsSafeRelativeAssetPath(relativeAssetPath)) {
        return {};
    }
    std::error_code ec;
    for (const MountedPatchEntry& patch : m_patches) {
        const std::filesystem::path candidate = patch.rootDirectory / relativeAssetPath;
        if (std::filesystem::exists(candidate, ec) && IsContainedWithin(patch.rootDirectory, candidate)) {
            return candidate;
        }
    }
    if (!m_baseContentRoot.empty()) {
        const std::filesystem::path baseCandidate = m_baseContentRoot / relativeAssetPath;
        if (std::filesystem::exists(baseCandidate, ec) &&
            IsContainedWithin(m_baseContentRoot, baseCandidate)) {
            return baseCandidate;
        }
    }
    return {};
}

} // namespace AE::Pack
