// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_library.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace AE::PoseDrive {

namespace {

[[nodiscard]] LibraryResult Fail(const LibraryCode code, std::string message) {
    LibraryResult result;
    result.code = code;
    result.message = std::move(message);
    return result;
}

/// Checks `database` and `clips` and works out what searching needs. On success `out` is filled.
[[nodiscard]] LibraryResult MakeEntry(std::shared_ptr<const PoseDatabase> database, const std::span<const LibraryClip> clips,
                                      LibraryEntry& out) {
    if (database == nullptr || !database->IsLoaded()) {
        return Fail(LibraryCode::NotLoaded, "The database is not loaded.");
    }
    const std::vector<DatabaseClip>& databaseClips = database->Clips();
    std::unordered_map<std::string, Asset::AssetGuid> byId;
    std::unordered_set<std::uint64_t> usedGuids;
    for (const LibraryClip& clip : clips) {
        const bool known = std::any_of(databaseClips.begin(), databaseClips.end(),
                                       [&](const DatabaseClip& c) { return c.id == clip.clipId; });
        if (!known) {
            return Fail(LibraryCode::UnknownClip, "The database has no clip \"" + clip.clipId + "\".");
        }
        if (!byId.emplace(clip.clipId, clip.guid).second) {
            return Fail(LibraryCode::UnknownClip, "The clip \"" + clip.clipId + "\" is bound twice.");
        }
        if (clip.guid.value == 0U || !usedGuids.insert(clip.guid.value).second) {
            return Fail(LibraryCode::DuplicateGuid, "The clip \"" + clip.clipId + "\" has no asset, or shares its asset with another clip.");
        }
    }
    LibraryEntry entry;
    entry.database = std::move(database);
    entry.clipGuids.reserve(databaseClips.size());
    for (const DatabaseClip& clip : databaseClips) {
        const auto found = byId.find(clip.id);
        if (found == byId.end()) {
            return Fail(LibraryCode::UnboundClip, "The database clip \"" + clip.id + "\" has no asset bound to it.");
        }
        entry.clipGuids.push_back(found->second);
    }

    // The rows of each clip must be one run, in time order: that is how the builder writes them, and it lets a
    // (clip, time) pair be found by bisection.
    const PoseDatabase& db = *entry.database;
    entry.clipFirstRow.assign(databaseClips.size(), 0U);
    entry.clipEndRow.assign(databaseClips.size(), 0U);
    std::vector<bool> seen(databaseClips.size(), false);
    std::int64_t current = -1;
    float lastTime = 0.0F;
    for (std::uint32_t row = 0U; row < db.SampleCount(); ++row) {
        const DatabaseSample sample = db.Sample(row);
        if (sample.clip >= databaseClips.size()) {
            return Fail(LibraryCode::RowsNotGroupedByClip, "A sample names a clip the database does not have.");
        }
        if (static_cast<std::int64_t>(sample.clip) != current) {
            if (seen[sample.clip]) {
                return Fail(LibraryCode::RowsNotGroupedByClip, "The rows of clip \"" + databaseClips[sample.clip].id + "\" are not one run.");
            }
            seen[sample.clip] = true;
            current = sample.clip;
            entry.clipFirstRow[sample.clip] = row;
        } else if (sample.time < lastTime) {
            return Fail(LibraryCode::RowsNotGroupedByClip, "The rows of clip \"" + databaseClips[sample.clip].id + "\" are not in time order.");
        }
        lastTime = sample.time;
        entry.clipEndRow[sample.clip] = row + 1U;
    }

    // Where each schema block sits in a row.
    const PoseSchema& schema = db.Schema();
    std::uint32_t dimension = 0U;
    for (const FeatureChannel& channel : schema.channels) {
        for (std::size_t offset = 0U; offset < channel.offsetsSeconds.size(); ++offset) {
            ChannelSpan span;
            span.channelId = channel.id;
            span.kind = channel.kind;
            span.offsetIndex = static_cast<std::uint32_t>(offset);
            span.offsetCount = static_cast<std::uint32_t>(channel.offsetsSeconds.size());
            span.firstDimension = dimension;
            span.dimensions = ChannelKindDimensions(channel.kind);
            dimension += span.dimensions;
            entry.spans.push_back(std::move(span));
        }
    }
    const CompiledSchema& compiled = db.Compiled();
    bool same = dimension == db.Dimensions() && entry.spans.size() == compiled.blocks.size();
    for (std::size_t i = 0U; same && i < entry.spans.size(); ++i) {
        same = entry.spans[i].kind == compiled.blocks[i].kind;
    }
    if (!same) {
        return Fail(LibraryCode::SchemaMismatch, "The database's schema does not describe its rows.");
    }
    out = std::move(entry);
    return LibraryResult{LibraryCode::Ok, {}};
}

} // namespace

std::int32_t LibraryEntry::ClipOf(const Asset::AssetGuid guid) const noexcept {
    for (std::size_t i = 0U; i < clipGuids.size(); ++i) {
        if (clipGuids[i].value == guid.value) {
            return static_cast<std::int32_t>(i);
        }
    }
    return -1;
}

std::int64_t LibraryEntry::NearestRow(const std::uint32_t clip, const double timeSeconds) const noexcept {
    if (clip >= clipFirstRow.size() || clipFirstRow[clip] >= clipEndRow[clip]) {
        return -1;
    }
    std::uint32_t low = clipFirstRow[clip];
    std::uint32_t high = clipEndRow[clip];   // first row whose time is >= timeSeconds
    while (low < high) {
        const std::uint32_t middle = low + (high - low) / 2U;
        if (static_cast<double>(database->Sample(middle).time) < timeSeconds) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    if (low == clipEndRow[clip]) {
        return static_cast<std::int64_t>(low) - 1;
    }
    if (low > clipFirstRow[clip] &&
        timeSeconds - static_cast<double>(database->Sample(low - 1U).time) <=
            static_cast<double>(database->Sample(low).time) - timeSeconds) {
        return static_cast<std::int64_t>(low) - 1;
    }
    return static_cast<std::int64_t>(low);
}

LibraryResult PoseDatabaseLibrary::Add(std::string id, std::shared_ptr<const PoseDatabase> database,
                                       const std::span<const LibraryClip> clips) {
    if (id.empty()) {
        return Fail(LibraryCode::EmptyId, "A database needs a name.");
    }
    LibraryEntry entry;
    if (LibraryResult made = MakeEntry(std::move(database), clips, entry); !made.IsOk()) {
        return made;
    }
    std::lock_guard lock(m_mutex);
    if (!m_entries.emplace(std::move(id), std::make_shared<const LibraryEntry>(std::move(entry))).second) {
        return Fail(LibraryCode::DuplicateId, "A database with that name is in the library already.");
    }
    return LibraryResult{LibraryCode::Ok, {}};
}

LibraryResult PoseDatabaseLibrary::Replace(const std::string& id, std::shared_ptr<const PoseDatabase> database,
                                           const std::span<const LibraryClip> clips) {
    LibraryEntry entry;
    if (LibraryResult made = MakeEntry(std::move(database), clips, entry); !made.IsOk()) {
        return made;
    }
    std::lock_guard lock(m_mutex);
    const auto found = m_entries.find(id);
    if (found == m_entries.end()) {
        return Fail(LibraryCode::NotLoaded, "There is no database of that name to replace.");
    }
    found->second = std::make_shared<const LibraryEntry>(std::move(entry));
    return LibraryResult{LibraryCode::Ok, {}};
}

bool PoseDatabaseLibrary::Remove(const std::string& id) {
    std::lock_guard lock(m_mutex);
    return m_entries.erase(id) > 0U;
}

std::shared_ptr<const LibraryEntry> PoseDatabaseLibrary::Find(const std::string& id) const {
    std::lock_guard lock(m_mutex);
    const auto found = m_entries.find(id);
    return found == m_entries.end() ? nullptr : found->second;
}

std::size_t PoseDatabaseLibrary::Count() const {
    std::lock_guard lock(m_mutex);
    return m_entries.size();
}

} // namespace AE::PoseDrive
