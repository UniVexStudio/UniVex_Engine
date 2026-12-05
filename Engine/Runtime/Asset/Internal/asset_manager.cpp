// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "asset_manager.h"

#include <exception>
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <functional>
#include <mutex>
#include <string>
#include <system_error>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

#include "asset_load_completed_event.h"
#include "i_hot_reload.h"
#include "engine_assert.h"
#include "logging_macros.h"
#include "job_counter.h"

namespace AE::Asset {

struct AssetManagerRecord {
    std::type_index type{typeid(void)};
    AssetLoadState state = AssetLoadState::Loading;
    void* data = nullptr;
    std::function<void(void*)> destroy;
    std::string failureReason;
    int refCount = 0;
    std::size_t residentBytes = 0;
    bool sizeKnown = false;
    /// A reload asked for while a load was still running: the file may have changed after that
    /// load read it, so it runs again (from `reloadPath`) as soon as the running one lands.
    bool reloadQueued = false;
    std::filesystem::path reloadPath;
};

namespace {

struct RetiredPayload {
    void* data = nullptr;
    std::function<void(void*)> destroy;
};

} // namespace

struct AssetManager::Impl {
    Threading::IThreadPool& threadPool;
    Events::IEventSystem& eventSystem;
    IHotReload* hotReload;
    mutable std::mutex mutex;
    std::unordered_map<std::type_index, AssetLoaderInfo> loaders;
    std::unordered_map<AssetGuid, AssetManagerRecord> records;
    std::vector<RetiredPayload> retiredPayloads;
    Threading::JobCounter pendingJobs;
    bool shuttingDown = false;
    std::size_t residentBytes = 0;
    std::size_t peakResidentBytes = 0;
    std::size_t budget = 0;
};

AssetManager::AssetManager(Threading::IThreadPool& threadPool, Events::IEventSystem& eventSystem,
                                  IHotReload* hotReload)
    : m_impl(std::make_unique<Impl>(threadPool, eventSystem, hotReload)) {}

AssetManager::~AssetManager() {
    // Every in-flight job captures `this` — wait for all of them to finish before m_impl (and
    // this object) is torn down, or a still-running job would dereference a dangling pointer.
    m_impl->pendingJobs.Wait();
    decltype(m_impl->records) records;
    std::vector<RetiredPayload> retired;
    {
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->shuttingDown = true;
        records.swap(m_impl->records);
        retired.swap(m_impl->retiredPayloads);
    }
    // Destruction may release dependent AssetHandles back into this manager. Keep the
    // implementation alive and ignore refcount changes during this final ownership drain.
    for (RetiredPayload& stale : retired) {
        if (stale.data != nullptr && stale.destroy) stale.destroy(stale.data);
    }
    for (auto& entry : records) {
        auto& record = entry.second;
        if (m_impl->hotReload != nullptr) m_impl->hotReload->Untrack(entry.first);
        if (record.data != nullptr && record.destroy) record.destroy(record.data);
    }
}

void AssetManager::RegisterLoaderErased(std::type_index type, AssetLoaderInfo info) {
    const std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->loaders[type] = std::move(info);
}

void AssetManager::LoadErased(AssetGuid guid, std::type_index type, IAssetDatabase& assetDatabase) {
    bool missingLoader = false;
    {
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto existingIt = m_impl->records.find(guid);
        if (existingIt != m_impl->records.end()) {
            if (existingIt->second.type != type) throw std::invalid_argument("Asset GUID requested with a different payload type");
            ++existingIt->second.refCount;
            return;
        }

        const auto loaderIt = m_impl->loaders.find(type);
        AssetManagerRecord record;
        record.type = type;
        record.refCount = 1;
        if (loaderIt == m_impl->loaders.end()) {
            record.state = AssetLoadState::Failed;
            record.failureReason = "no loader registered for asset type";
            missingLoader = true;
        } else {
            record.state = AssetLoadState::Loading;
            record.destroy = loaderIt->second.destroy;
        }
        m_impl->records.emplace(guid, std::move(record));
    }

    if (missingLoader) {
        AE_ERROR("AssetManager: no loader registered for requested asset type (GUID {})", guid.value);
        m_impl->eventSystem.QueueEvent(AssetLoadCompletedEvent{guid, false});
        return;
    }

    std::filesystem::path path;
    try {
        path = assetDatabase.Resolve(guid);
    } catch (const std::exception& exception) {
        FailResolution(guid, "asset database resolver threw: " + std::string(exception.what()));
        return;
    } catch (...) {
        FailResolution(guid, "asset database resolver threw an unknown exception");
        return;
    }
    m_impl->threadPool.Submit([this, guid, type, path]() { ExecuteLoad(guid, type, path); },
                                  m_impl->pendingJobs);
}

void AssetManager::Reload(AssetGuid guid, IAssetDatabase& assetDatabase) {
    // Resolved first, outside the manager's lock, so a reload that has to wait for a running load
    // can be queued with the path it will read.
    std::filesystem::path path;
    std::string resolveError;
    try {
        path = assetDatabase.Resolve(guid);
    } catch (const std::exception& exception) {
        resolveError = "asset database resolver threw: " + std::string(exception.what());
    } catch (...) {
        resolveError = "asset database resolver threw an unknown exception";
    }
    std::type_index type(typeid(void));
    {
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto it = m_impl->records.find(guid);
        if (it == m_impl->records.end()) {
            AE_WARNING("AssetManager: Reload() called for untracked GUID {}", guid.value);
            return;
        }
        if (it->second.state == AssetLoadState::Loading) {
            // Skipping it would keep whatever the running load read, which can be the file as it
            // was before this change (a tool rewrote it while it was being loaded): run it again.
            if (resolveError.empty()) {
                it->second.reloadQueued = true;
                it->second.reloadPath = path;
            }
            return;
        }
        it->second.state = AssetLoadState::Loading;
        it->second.failureReason.clear();
        type = it->second.type;
    }
    if (!resolveError.empty()) {
        FailResolution(guid, std::move(resolveError));
        return;
    }
    m_impl->threadPool.Submit([this, guid, type, path]() { ExecuteLoad(guid, type, path); },
                                  m_impl->pendingJobs);
}

void AssetManager::ExecuteLoad(AssetGuid guid, std::type_index type, std::filesystem::path path) {
    {
        std::vector<AssetManagerRecord> toDestroy;
        {
            const std::lock_guard<std::mutex> lock(m_impl->mutex);
            if (m_impl->budget != 0) {
                CollectUnreferencedRecordsLocked(toDestroy);
            }
        }
        for (AssetManagerRecord& record : toDestroy) {
            if (record.data != nullptr && record.destroy) {
                record.destroy(record.data);
            }
        }
    }
    std::function<void*(const std::filesystem::path&, bool&)> loadFunc;
    std::function<std::size_t(const void*)> sizeFunc;
    std::function<void(void*)> candidateDestroy;
    {
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto loaderIt = m_impl->loaders.find(type);
        if (loaderIt != m_impl->loaders.end()) {
            loadFunc = loaderIt->second.load;
            sizeFunc = loaderIt->second.residentBytes;
            candidateDestroy = loaderIt->second.destroy;
        }
    }

    bool success = false;
    void* newData = nullptr;
    std::string failureReason;
    if (!path.empty() && loadFunc) {
        try {
            newData = loadFunc(path, success);
        } catch (const std::exception& exception) {
            failureReason = "asset loader threw: " + std::string(exception.what());
        } catch (...) {
            failureReason = "asset loader threw an unknown exception";
        }
    }

    if (path.empty()) {
        failureReason = "asset database resolved no path";
    } else if (!loadFunc) {
        failureReason = "no loader registered for asset type";
    } else {
        std::error_code existsError;
        if (!std::filesystem::exists(path, existsError)) {
            failureReason = existsError ? "asset file existence check failed: " + existsError.message()
                                        : "asset file does not exist";
        } else if (!success && failureReason.empty()) {
            failureReason = "registered asset loader rejected file";
        }
    }

    std::size_t newBytes = 0;
    if (success && newData != nullptr) {
        try { if (sizeFunc) newBytes = sizeFunc(newData); }
        catch (...) { success = false; failureReason = "asset resident size callback failed"; }
    }
    void* rejectedData = nullptr;
    void* oldData = nullptr;
    std::function<void(void*)> destroyFunc;
    {
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto it = m_impl->records.find(guid);
        if (it != m_impl->records.end()) {
            oldData = it->second.data;
            const auto remaining = m_impl->residentBytes - it->second.residentBytes;
            if (success && ((m_impl->budget != 0 && (!sizeFunc ||
                newBytes > m_impl->budget || remaining > m_impl->budget - newBytes)) ||
                newBytes > std::numeric_limits<std::size_t>::max() - remaining)) {
                success = false;
                failureReason = !sizeFunc ? "finite asset budget requires a resident size callback"
                                         : "asset resident memory budget exceeded; release unused handles and retry";
            }
            if (!success && newData != nullptr) rejectedData = newData;
            if (success) {
                m_impl->residentBytes = remaining + newBytes;
                m_impl->peakResidentBytes = std::max(m_impl->peakResidentBytes, m_impl->residentBytes);
                it->second.residentBytes = newBytes;
                it->second.sizeKnown = static_cast<bool>(sizeFunc);
                destroyFunc = it->second.destroy;
                if (oldData != nullptr && destroyFunc) {
                    m_impl->retiredPayloads.push_back(RetiredPayload{oldData, destroyFunc});
                }
                it->second.data = newData;
                // Keep Loading until tracking is installed. Otherwise a caller can observe
                // Ready, change the file, and let the first poll baseline that newer version.
                it->second.failureReason.clear();
            } else if (oldData != nullptr) {
                // A failed reload is failure-atomic: retain the last-known-good data and expose
                // the reload diagnostic while keeping the handle ready for existing consumers.
                it->second.state = AssetLoadState::Loaded;
                it->second.failureReason = failureReason;
            } else {
                it->second.data = nullptr;
                it->second.state = AssetLoadState::Failed;
                it->second.failureReason = failureReason;
            }
        }
    }
    if (rejectedData != nullptr && candidateDestroy) candidateDestroy(rejectedData);
    const auto publishReady = [this, guid]() {
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto it = m_impl->records.find(guid);
        if (it != m_impl->records.end()) it->second.state = AssetLoadState::Loaded;
    };
    if (!success) {
        AE_ERROR("AssetManager: failed to load asset GUID {} from \"{}\"", guid.value, path.string());
    } else {
        // Tracking stays outside the manager lock, matching external hook semantics. Loading
        // pins the record against collection during this handoff, even when no handle remains.
        try {
            if (m_impl->hotReload != nullptr) m_impl->hotReload->Track(guid);
        } catch (...) {
            // Retain the existing successful-payload semantics if an optional hook throws.
            publishReady();
            throw;
        }
        publishReady();
    }

    m_impl->eventSystem.QueueEvent(AssetLoadCompletedEvent{guid, success});

    // A reload asked for while this load ran: load again, now that this one has landed.
    std::filesystem::path again;
    bool requeue = false;
    {
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto it = m_impl->records.find(guid);
        if (it != m_impl->records.end() && it->second.reloadQueued) {
            it->second.reloadQueued = false;
            again = std::move(it->second.reloadPath);
            it->second.reloadPath.clear();
            if (it->second.state != AssetLoadState::Loading) {
                it->second.state = AssetLoadState::Loading;
                it->second.failureReason.clear();
                requeue = true;
            }
        }
    }
    if (requeue) {
        m_impl->threadPool.Submit([this, guid, type, again]() { ExecuteLoad(guid, type, again); },
                                      m_impl->pendingJobs);
    }
}

void AssetManager::FailResolution(AssetGuid guid, std::string failureReason) {
    {
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto it = m_impl->records.find(guid);
        if (it == m_impl->records.end()) {
            return;
        }
        it->second.state = it->second.data != nullptr ? AssetLoadState::Loaded : AssetLoadState::Failed;
        it->second.failureReason = std::move(failureReason);
    }
    AE_ERROR("AssetManager: failed to resolve asset GUID {}", guid.value);
    m_impl->eventSystem.QueueEvent(AssetLoadCompletedEvent{guid, false});
}

void AssetManager::CollectUnreferencedRecordsLocked(std::vector<AssetManagerRecord>& outToDestroy) {
    for (auto it = m_impl->records.begin(); it != m_impl->records.end();) {
        AssetManagerRecord& record = it->second;
        if (record.refCount == 0 && record.state != AssetLoadState::Loading) {
            if (m_impl->hotReload != nullptr) {
                m_impl->hotReload->Untrack(it->first);
            }
            m_impl->residentBytes -= record.residentBytes;
            outToDestroy.push_back(std::move(record));
            it = m_impl->records.erase(it);
        } else {
            ++it;
        }
    }
}

void AssetManager::CollectGarbage() {
    std::vector<AssetManagerRecord> toDestroy;
    std::vector<RetiredPayload> retired;
    {
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        retired.swap(m_impl->retiredPayloads);
        CollectUnreferencedRecordsLocked(toDestroy);
    }
    for (RetiredPayload& stale : retired) {
        if (stale.data != nullptr && stale.destroy) {
            stale.destroy(stale.data);
        }
    }
    for (AssetManagerRecord& record : toDestroy) {
        if (record.data != nullptr && record.destroy) {
            record.destroy(record.data);
        }
    }
}

void AssetManager::SetResidentBudget(std::size_t bytes) {
    {
        const std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (bytes != 0) for (const auto& [guid, record] : m_impl->records) {
            static_cast<void>(guid);
            if (record.data != nullptr && !record.sizeKnown)
                throw std::logic_error("Release unsized assets before enabling a finite budget");
        }
        m_impl->budget = bytes;
    }
    CollectGarbage();
}
std::size_t AssetManager::GetResidentBytes() const {
    const std::lock_guard<std::mutex> lock(m_impl->mutex); return m_impl->residentBytes;
}
std::size_t AssetManager::GetPeakResidentBytes() const {
    const std::lock_guard<std::mutex> lock(m_impl->mutex); return m_impl->peakResidentBytes;
}
std::size_t AssetManager::GetLoadedAssetCount() const {
    const std::lock_guard<std::mutex> lock(m_impl->mutex);
    std::size_t count = 0;
    for (const auto& [guid, record] : m_impl->records) {
        if (record.state == AssetLoadState::Loaded) {
            ++count;
        }
    }
    return count;
}

AssetLoadState AssetManager::GetStateErased(AssetGuid guid) const {
    const std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto it = m_impl->records.find(guid);
    return it == m_impl->records.end() ? AssetLoadState::NotLoaded : it->second.state;
}

std::string AssetManager::GetFailureReasonErased(AssetGuid guid) const {
    const std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto it = m_impl->records.find(guid);
    return it == m_impl->records.end() ? std::string{} : it->second.failureReason;
}

void* AssetManager::TryGetErased(AssetGuid guid) {
    const std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto it = m_impl->records.find(guid);
    if (it == m_impl->records.end() || it->second.state != AssetLoadState::Loaded) {
        return nullptr;
    }
    return it->second.data;
}

void AssetManager::AddRefErased(AssetGuid guid) {
    const std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return;
    const auto it = m_impl->records.find(guid);
    if (it == m_impl->records.end()) {
        AE_ASSERT(it != m_impl->records.end());
        return;
    }
    ++it->second.refCount;
}

void AssetManager::ReleaseErased(AssetGuid guid) {
    const std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shuttingDown) return;
    const auto it = m_impl->records.find(guid);
    if (it == m_impl->records.end() || it->second.refCount == 0U) {
        AE_ASSERT(it != m_impl->records.end());
        if (it != m_impl->records.end()) {
            AE_ASSERT(it->second.refCount > 0);
        }
        return;
    }
    --it->second.refCount;
}

} // namespace AE::Asset
