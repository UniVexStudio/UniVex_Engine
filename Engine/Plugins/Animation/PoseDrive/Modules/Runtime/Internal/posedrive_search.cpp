// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_search.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace AE::PoseDrive {

namespace {

[[nodiscard]] SearchOutcome Fail(const SearchCode code, std::string message) {
    SearchOutcome outcome;
    outcome.code = code;
    outcome.message = std::move(message);
    return outcome;
}

constexpr std::uint64_t kFnvOffset = 0xCBF29CE484222325ULL;
constexpr std::uint64_t kFnvPrime = 0x00000100000001B3ULL;

void Mix(std::uint64_t& hash, const void* data, const std::size_t length) noexcept {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0U; i < length; ++i) {
        hash = (hash ^ bytes[i]) * kFnvPrime;
    }
}

template <typename T>
void MixValue(std::uint64_t& hash, const T& value) noexcept {
    Mix(hash, &value, sizeof(T));
}

} // namespace

SearchOutcome SearchPoseDatabase(const PoseDatabase& database, const SearchQuery& query, const std::span<SearchHit> out) {
    if (!Native::IsAvailable()) {
        return Fail(SearchCode::Unavailable, "The Rust core is not part of this build.");
    }
    if (!database.IsLoaded()) {
        return Fail(SearchCode::NotLoaded, "There is no database to search.");
    }
    if (query.k == 0U || query.k > Native::kMaximumNeighbours || out.size() < query.k ||
        query.features.size() != database.Dimensions()) {
        return Fail(SearchCode::InvalidQuery, "The query needs one value per dimension, and 1 to 64 neighbours with room for them.");
    }
    std::array<float, kMaximumFeatureDimensions> normalized{};
    const std::span<float> values(normalized.data(), database.Dimensions());
    if (query.normalized) {
        for (std::size_t i = 0U; i < query.features.size(); ++i) {
            if (!std::isfinite(query.features[i])) {
                return Fail(SearchCode::InvalidQuery, "The query holds a value that is not finite.");
            }
            values[i] = query.features[i];
        }
    } else if (!database.NormalizeQuery(query.features, values)) {
        return Fail(SearchCode::InvalidQuery, "The query holds a value that is not finite.");
    }
    Native::SearchRequest request;
    request.query = values;
    request.k = query.k;
    request.filter = query.filter;
    request.backend = query.backend;
    request.kernel = query.kernel;
    std::array<std::uint32_t, Native::kMaximumNeighbours> rows{};
    std::array<float, Native::kMaximumNeighbours> distances{};
    SearchOutcome outcome;
    const Native::Status status = Native::Search(database.Image(), request, rows, distances, outcome.stats);
    if (status != Native::Status::Ok) {
        return Fail(SearchCode::NativeFailure, std::string("The search failed: ") + Native::StatusName(status) + ".");
    }
    outcome.found = outcome.stats.found;
    for (std::uint32_t i = 0U; i < outcome.found; ++i) {
        out[i] = SearchHit{rows[i], distances[i]};
    }
    outcome.code = SearchCode::Ok;
    return outcome;
}

SearchCache::SearchCache(const SearchSettings& settings) : m_settings(settings) {}

void SearchCache::Clear() noexcept {
    m_entries.clear();
}

std::uint64_t SearchCache::KeyOf(const PoseDatabase& database, const SearchQuery& query) noexcept {
    std::uint64_t hash = kFnvOffset;
    MixValue(hash, database.LayoutHash());
    MixValue(hash, query.k);
    MixValue(hash, query.filter.requireAll);
    MixValue(hash, query.filter.requireAny);
    MixValue(hash, query.filter.forbid);
    MixValue(hash, query.backend);
    MixValue(hash, query.kernel);
    MixValue(hash, query.normalized);
    Mix(hash, query.features.data(), query.features.size_bytes());
    return hash;
}

bool SearchCache::Same(const Entry& entry, const PoseDatabase& database, const SearchQuery& query) noexcept {
    return entry.layoutHash == database.LayoutHash() && entry.k == query.k &&
           entry.filter.requireAll == query.filter.requireAll && entry.filter.requireAny == query.filter.requireAny &&
           entry.filter.forbid == query.filter.forbid && entry.backend == query.backend && entry.kernel == query.kernel &&
           entry.normalized == query.normalized &&
           entry.features.size() == query.features.size() &&
           std::memcmp(entry.features.data(), query.features.data(), query.features.size_bytes()) == 0;
}

SearchOutcome SearchCache::Search(const PoseDatabase& database, const SearchQuery& query, const std::span<SearchHit> out,
                                  const std::uint64_t frame) {
    if (database.IsLoaded() && query.k != 0U && query.k <= Native::kMaximumNeighbours && out.size() >= query.k) {
        const std::uint64_t key = KeyOf(database, query);
        const auto found = m_entries.find(key);
        if (found != m_entries.end() && Same(found->second, database, query) &&
            frame >= found->second.storedFrame && frame - found->second.storedFrame <= m_settings.cacheMaxAgeFrames) {
            Entry& entry = found->second;
            entry.lastUsedFrame = frame;
            std::copy(entry.hits.begin(), entry.hits.end(), out.begin());
            ++m_hits;
            SearchOutcome outcome;
            outcome.code = SearchCode::Ok;
            outcome.found = static_cast<std::uint32_t>(entry.hits.size());
            outcome.stats = entry.stats;
            outcome.fromCache = true;
            return outcome;
        }
    }

    ++m_misses;
    SearchOutcome outcome = SearchPoseDatabase(database, query, out);
    if (!outcome.IsOk() || m_settings.cacheCapacity == 0U) {
        return outcome;
    }
    const std::uint64_t key = KeyOf(database, query);
    if (m_entries.size() >= m_settings.cacheCapacity && m_entries.find(key) == m_entries.end()) {
        // Make room by dropping the entry used longest ago.
        const auto oldest = std::min_element(m_entries.begin(), m_entries.end(), [](const auto& a, const auto& b) {
            return a.second.lastUsedFrame < b.second.lastUsedFrame;
        });
        m_entries.erase(oldest);
    }
    Entry entry;
    entry.features.assign(query.features.begin(), query.features.end());
    entry.k = query.k;
    entry.filter = query.filter;
    entry.backend = query.backend;
    entry.kernel = query.kernel;
    entry.normalized = query.normalized;
    entry.layoutHash = database.LayoutHash();
    entry.hits.assign(out.begin(), out.begin() + outcome.found);
    entry.stats = outcome.stats;
    entry.storedFrame = frame;
    entry.lastUsedFrame = frame;
    m_entries[key] = std::move(entry);
    return outcome;
}

} // namespace AE::PoseDrive
