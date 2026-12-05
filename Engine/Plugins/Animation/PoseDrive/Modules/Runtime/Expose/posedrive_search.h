// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_config.h"
#include "posedrive_database.h"
#include "posedrive_native.h"

#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace AE::PoseDrive {

// Nearest-pose search over a `PoseDatabase`. The answer is exact: the `k` samples whose features are closest to the
// query, whichever backend the database was built with (see the builder); the backend only decides how much work
// that takes.

/// One result: the sample's row in the database and its squared distance to the query in the database's normalized,
/// weighted feature space (smaller is closer).
struct SearchHit final {
    std::uint32_t row = 0U;
    float distance = 0.0F;

    [[nodiscard]] bool operator==(const SearchHit&) const noexcept = default;
};

struct SearchQuery final {
    /// Raw feature values, one per database dimension, as the schema's channels produce them.
    std::span<const float> features;
    /// How many neighbours to return, 1 to `Native::kMaximumNeighbours`.
    std::uint32_t k = 1U;
    Native::SearchFilter filter;
    /// `FromFile` uses the database's own index; the others force one (an index the file lacks is an error).
    Native::SearchBackend backend = Native::SearchBackend::FromFile;
    Native::Kernel kernel = Native::Kernel::Auto;
    /// True when `features` are already in the database's stored space (normalized and weighted) instead of raw.
    bool normalized = false;
};

enum class SearchCode : std::uint8_t {
    Ok = 0,
    Unavailable,
    NotLoaded,
    InvalidQuery,
    NativeFailure,
};

struct SearchOutcome final {
    SearchCode code = SearchCode::NotLoaded;
    std::string message;
    /// Results written to the caller's span.
    std::uint32_t found = 0U;
    Native::SearchStats stats;
    /// True when the answer came from the cache and no search ran.
    bool fromCache = false;

    [[nodiscard]] bool IsOk() const noexcept {
        return code == SearchCode::Ok;
    }
};

/// Searches `database`. `out` must hold at least `query.k` hits and receives the best first.
[[nodiscard]] SearchOutcome SearchPoseDatabase(const PoseDatabase& database, const SearchQuery& query,
                                               std::span<SearchHit> out);

/// Remembers recent answers so a character that asks the same question again within a few frames does not search
/// again. The size and the lifetime of an entry come from the config (`SearchSettings`). One cache serves one
/// database at a time; clear it when the database changes (`Clear` or a different layout hash does that).
class SearchCache final {
public:
    explicit SearchCache(const SearchSettings& settings = {});

    /// Searches through the cache. `frame` is the caller's frame counter: an entry older than the configured number
    /// of frames is not used. A repeated identical query gives the identical answer.
    [[nodiscard]] SearchOutcome Search(const PoseDatabase& database, const SearchQuery& query,
                                       std::span<SearchHit> out, std::uint64_t frame);

    void Clear() noexcept;

    [[nodiscard]] std::size_t Size() const noexcept {
        return m_entries.size();
    }
    [[nodiscard]] std::uint64_t Hits() const noexcept {
        return m_hits;
    }
    [[nodiscard]] std::uint64_t Misses() const noexcept {
        return m_misses;
    }

private:
    struct Entry final {
        std::vector<float> features;
        std::uint32_t k = 0U;
        Native::SearchFilter filter;
        Native::SearchBackend backend = Native::SearchBackend::FromFile;
        Native::Kernel kernel = Native::Kernel::Auto;
        bool normalized = false;
        std::uint64_t layoutHash = 0U;
        std::vector<SearchHit> hits;
        Native::SearchStats stats;
        std::uint64_t storedFrame = 0U;
        std::uint64_t lastUsedFrame = 0U;
    };

    [[nodiscard]] static std::uint64_t KeyOf(const PoseDatabase& database, const SearchQuery& query) noexcept;
    [[nodiscard]] static bool Same(const Entry& entry, const PoseDatabase& database, const SearchQuery& query) noexcept;

    SearchSettings m_settings;
    std::unordered_map<std::uint64_t, Entry> m_entries;
    std::uint64_t m_hits = 0U;
    std::uint64_t m_misses = 0U;
};

} // namespace AE::PoseDrive
