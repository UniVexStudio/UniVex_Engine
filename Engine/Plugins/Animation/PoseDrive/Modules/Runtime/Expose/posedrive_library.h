// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "asset_guid.h"
#include "posedrive_database.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace AE::PoseDrive {

// The pose databases the running game has loaded, by name, ready for graph nodes to search. A database knows its clips
// by id (the string a clip was cooked under); the engine plays clips by asset guid, so adding a database also says
// which guid each of its clips is. Adding checks everything a search later relies on, so a node never meets a
// database whose clips are unbound or whose rows are not grouped by clip.

/// Which asset a database clip id is.
struct LibraryClip final {
    std::string clipId;
    Asset::AssetGuid guid{};
};

/// Where one schema channel's values sit in a feature row.
struct ChannelSpan final {
    std::string channelId;
    ChannelKind kind = ChannelKind::JointPosition;
    /// Which of the channel's offsets this block is for.
    std::uint32_t offsetIndex = 0U;
    std::uint32_t offsetCount = 1U;
    std::uint32_t firstDimension = 0U;
    std::uint32_t dimensions = 0U;
};

/// A database as the library keeps it, with what searching it needs worked out once.
struct LibraryEntry final {
    std::shared_ptr<const PoseDatabase> database;
    /// By database clip index.
    std::vector<Asset::AssetGuid> clipGuids;
    /// By database clip index: its samples are the rows `[clipFirstRow, clipEndRow)`, in time order.
    std::vector<std::uint32_t> clipFirstRow;
    std::vector<std::uint32_t> clipEndRow;
    /// Every block of the schema, in row order.
    std::vector<ChannelSpan> spans;

    /// The database clip a guid is, or -1.
    [[nodiscard]] std::int32_t ClipOf(Asset::AssetGuid guid) const noexcept;
    /// The row of `clip` nearest to `timeSeconds`, or -1 when the clip has no rows.
    [[nodiscard]] std::int64_t NearestRow(std::uint32_t clip, double timeSeconds) const noexcept;
};

enum class LibraryCode : std::uint8_t {
    Ok = 0,
    NotLoaded,
    EmptyId,
    DuplicateId,
    UnboundClip,
    UnknownClip,
    DuplicateGuid,
    RowsNotGroupedByClip,
    SchemaMismatch,
};

struct LibraryResult final {
    LibraryCode code = LibraryCode::NotLoaded;
    std::string message;
    [[nodiscard]] bool IsOk() const noexcept {
        return code == LibraryCode::Ok;
    }
};

/// Thread-safe. Entries are shared, so a node that found one keeps it alive while the library replaces or drops it.
class PoseDatabaseLibrary final {
public:
    /// Adds `database` under `id`, with one binding for each of its clips.
    [[nodiscard]] LibraryResult Add(std::string id, std::shared_ptr<const PoseDatabase> database,
                                    std::span<const LibraryClip> clips);
    /// Replaces the database under `id` (it must exist) after the same checks; the old one stays alive for anyone using it.
    [[nodiscard]] LibraryResult Replace(const std::string& id, std::shared_ptr<const PoseDatabase> database,
                                        std::span<const LibraryClip> clips);
    bool Remove(const std::string& id);
    [[nodiscard]] std::shared_ptr<const LibraryEntry> Find(const std::string& id) const;
    [[nodiscard]] std::size_t Count() const;

private:
    mutable std::mutex m_mutex;
    std::unordered_map<std::string, std::shared_ptr<const LibraryEntry>> m_entries;
};

} // namespace AE::PoseDrive
