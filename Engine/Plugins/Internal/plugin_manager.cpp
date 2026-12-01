// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "plugin_manager.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <system_error>
#include <tuple>

namespace AE::Plugins {
namespace {

constexpr std::size_t kMaximumManifestBytes = 64U * 1024U;

[[nodiscard]] bool IsValidPluginId(const std::string& id) {
    if (id.empty() || id.size() > 64U) {
        return false;
    }
    return std::all_of(id.begin(), id.end(), [](const unsigned char c) { return std::islower(c) != 0 || std::isdigit(c) != 0 || c == '.' || c == '-' || c == '_'; });
}

/// "1.2.3" (or "1.2", "1") into a version; false when a part is not a small number.
[[nodiscard]] bool ParseVersion(const std::string& text, NativePluginVersion& out) {
    std::istringstream stream(text);
    unsigned parts[3] = {0U, 0U, 0U};
    int count = 0;
    std::string part;
    while (std::getline(stream, part, '.')) {
        if (count == 3 || part.empty() || part.size() > 5U ||
            !std::all_of(part.begin(), part.end(), [](const unsigned char c) { return std::isdigit(c) != 0; })) {
            return false;
        }
        const unsigned value = static_cast<unsigned>(std::stoul(part));
        if (value > 65535U) {
            return false;
        }
        parts[count++] = value;
    }
    if (count == 0) {
        return false;
    }
    out = NativePluginVersion{static_cast<std::uint16_t>(parts[0]), static_cast<std::uint16_t>(parts[1]), static_cast<std::uint16_t>(parts[2])};
    return true;
}

/// A library name that stays inside the plugin's folder: no separators, no ".." .
[[nodiscard]] bool IsPlainFileName(const std::string& name) {
    return !name.empty() && name.size() <= 128U && name.find('/') == std::string::npos && name.find('\\') == std::string::npos &&
           name != "." && name != "..";
}

[[nodiscard]] std::string Failure(PluginInfo& info, std::string reason) {
    info.state = PluginState::Failed;
    info.reason = std::move(reason);
    return info.reason;
}

} // namespace

PluginManager::PluginManager() noexcept : m_host(m_registry) {}

std::string_view PluginManager::CurrentPlatform() noexcept {
#if defined(_WIN32)
    return "windows";
#elif defined(__ANDROID__)
    return "android";
#elif defined(__APPLE__)
    return "macos";
#else
    return "linux";
#endif
}

namespace {

/// The ids in the array `key` of the settings file (valid ids only); empty when the file is missing or damaged.
std::set<std::string> ReadIdList(const std::filesystem::path& file, const char* const key) {
    std::set<std::string> ids;
    std::ifstream stream(file);
    if (!stream) {
        return ids;
    }
    try {
        const nlohmann::json json = nlohmann::json::parse(stream);
        if (json.is_object() && json.contains(key) && json[key].is_array()) {
            for (const nlohmann::json& id : json[key]) {
                if (id.is_string() && IsValidPluginId(id.get<std::string>())) {
                    ids.insert(id.get<std::string>());
                }
            }
        }
    } catch (const std::exception&) {
        ids.clear();
    }
    return ids;
}

[[nodiscard]] bool VersionLess(const NativePluginVersion& a, const NativePluginVersion& b) {
    return std::tie(a.major, a.minor, a.patch) < std::tie(b.major, b.minor, b.patch);
}

[[nodiscard]] std::string VersionText(const NativePluginVersion& v) {
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}

} // namespace

std::set<std::string> PluginManager::ReadDisabledIds(const std::filesystem::path& file) {
    return ReadIdList(file, "disabled");
}

std::set<std::string> PluginManager::ReadEnabledIds(const std::filesystem::path& file) {
    return ReadIdList(file, "enabled");
}

bool PluginManager::WriteDisabledIds(const std::filesystem::path& file, const std::set<std::string>& ids, const std::set<std::string>& enabledIds) {
    std::error_code error;
    if (file.has_parent_path()) {
        std::filesystem::create_directories(file.parent_path(), error);
    }
    nlohmann::json json;
    json["disabled"] = nlohmann::json::array();
    for (const std::string& id : ids) {
        json["disabled"].push_back(id);
    }
    if (!enabledIds.empty()) {
        json["enabled"] = nlohmann::json::array();
        for (const std::string& id : enabledIds) {
            json["enabled"].push_back(id);
        }
    }
    std::ofstream stream(file, std::ios::trunc);
    if (!stream) {
        return false;
    }
    stream << json.dump(2) << '\n';
    return static_cast<bool>(stream);
}

void PluginManager::Discover(const std::filesystem::path& root, const std::string_view source, const std::string_view platform) {
    std::error_code error;
    if (!std::filesystem::is_directory(root, error)) {
        return;
    }
    std::vector<std::filesystem::path> folders;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(root, error)) {
        if (entry.is_directory(error)) {
            folders.push_back(entry.path());
        }
    }
    std::sort(folders.begin(), folders.end());
    for (const std::filesystem::path& folder : folders) {
        DiscoverFolder(folder, source, platform);
    }
}

void PluginManager::DiscoverFolder(const std::filesystem::path& folder, const std::string_view source, const std::string_view platform) {
    std::error_code error;
    const std::filesystem::path manifestPath = folder / "plugin.json";
    if (!std::filesystem::is_regular_file(manifestPath, error)) {
        return;
    }
    PluginInfo info;
    info.id = folder.filename().string();
    info.displayName = info.id;
    info.source = std::string(source);
    info.directory = folder;
    const auto fail = [&](const std::string& why) {
        Failure(info, "plugin.json: " + why);
        m_plugins.push_back(info);
    };
    const std::uintmax_t size = std::filesystem::file_size(manifestPath, error);
    if (error || size == 0U || size > kMaximumManifestBytes) {
        fail("the file is empty or larger than 64 KB");
        return;
    }
    nlohmann::json json;
    try {
        std::ifstream stream(manifestPath);
        json = nlohmann::json::parse(stream);
    } catch (const std::exception& problem) {
        fail(std::string("it is not valid JSON (") + problem.what() + ")");
        return;
    }
    if (!json.is_object() || !json.contains("id") || !json["id"].is_string()) {
        fail("it has no \"id\"");
        return;
    }
    info.id = json["id"].get<std::string>();
    if (!IsValidPluginId(info.id)) {
        fail("\"id\" must be 1 to 64 characters of lower-case letters, digits, '.', '-' and '_'");
        return;
    }
    if (json.contains("displayName") && json["displayName"].is_string()) {
        info.displayName = json["displayName"].get<std::string>().substr(0U, 80U);
    } else {
        info.displayName = info.id;
    }
    if (json.contains("description") && json["description"].is_string()) {
        info.description = json["description"].get<std::string>().substr(0U, 400U);
    }
    if (json.contains("category") && json["category"].is_string() && !json["category"].get<std::string>().empty()) {
        info.category = json["category"].get<std::string>().substr(0U, 40U);
    }
    if (json.contains("author") && json["author"].is_string()) {
        info.author = json["author"].get<std::string>().substr(0U, 80U);
    }
    if (json.contains("url") && json["url"].is_string()) {
        info.url = json["url"].get<std::string>().substr(0U, 300U);
    }
    if (json.contains("icon") && json["icon"].is_string() && !json["icon"].get<std::string>().empty()) {
        const std::string name = json["icon"].get<std::string>();
        if (!IsPlainFileName(name)) {
            fail("the icon name must be a plain file name inside the plugin's folder");
            return;
        }
        std::string extension = std::filesystem::path(name).extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".bmp" || extension == ".tga") {
            info.icon = folder / name;
        }
    }
    info.experimental = json.contains("experimental") && json["experimental"].is_boolean() && json["experimental"].get<bool>();
    info.enabledByDefault = !(json.contains("enabledByDefault") && json["enabledByDefault"].is_boolean() && !json["enabledByDefault"].get<bool>());
    if (json.contains("platforms") && json["platforms"].is_array()) {
        for (const nlohmann::json& name : json["platforms"]) {
            if (name.is_string() && info.platforms.size() < 16U) {
                info.platforms.push_back(name.get<std::string>());
            }
        }
    }
    if (json.contains("dependencies") && json["dependencies"].is_array()) {
        bool bad = false;
        for (const nlohmann::json& entry : json["dependencies"]) {
            PluginDependency dependency;
            std::string versionText;
            if (entry.is_string()) {
                dependency.id = entry.get<std::string>();
            } else if (entry.is_object() && entry.contains("id") && entry["id"].is_string()) {
                dependency.id = entry["id"].get<std::string>();
                if (entry.contains("version") && entry["version"].is_string()) {
                    versionText = entry["version"].get<std::string>();
                }
            }
            if (!IsValidPluginId(dependency.id) || (!versionText.empty() && !ParseVersion(versionText, dependency.minimumVersion)) ||
                info.dependencies.size() >= 32U) {
                bad = true;
                break;
            }
            info.dependencies.push_back(std::move(dependency));
        }
        if (bad) {
            fail("\"dependencies\" holds plugin ids, or {\"id\", \"version\"} entries with a version like 1.2.3");
            return;
        }
    }
    if (!json.contains("version") || !json["version"].is_string() || !ParseVersion(json["version"].get<std::string>(), info.version)) {
        fail("\"version\" must look like 1.2.3");
        return;
    }
    if (std::any_of(m_plugins.begin(), m_plugins.end(), [&](const PluginInfo& other) { return other.id == info.id && other.state != PluginState::Failed; })) {
        fail("another plugin already uses the id " + info.id);
        return;
    }
    if (json.contains("libraries") && json["libraries"].is_object()) {
        const nlohmann::json& libraries = json["libraries"];
        const std::string key(platform);
        if (libraries.contains(key) && libraries[key].is_string()) {
            const std::string name = libraries[key].get<std::string>();
            if (!IsPlainFileName(name)) {
                fail("the library name for " + key + " must be a plain file name inside the plugin's folder");
                return;
            }
            info.library = folder / name;
        }
    }
    info.enabled = m_disabled.count(info.id) == 0U && (info.enabledByDefault || m_enabledExplicitly.count(info.id) != 0U);
    if (!info.platforms.empty() && std::find(info.platforms.begin(), info.platforms.end(), std::string(platform)) == info.platforms.end()) {
        std::string list;
        for (const std::string& name : info.platforms) {
            list += (list.empty() ? "" : ", ") + name;
        }
        info.state = PluginState::Unsupported;
        info.reason = "For " + list + "; this is " + std::string(platform) + ".";
    }
    m_plugins.push_back(std::move(info));
}

void PluginManager::SetDisabledIds(std::set<std::string> ids) {
    m_disabled = std::move(ids);
    for (PluginInfo& info : m_plugins) {
        info.enabled = m_disabled.count(info.id) == 0U && (info.enabledByDefault || m_enabledExplicitly.count(info.id) != 0U);
    }
}

void PluginManager::SetEnabledIds(std::set<std::string> ids) {
    m_enabledExplicitly = std::move(ids);
    for (PluginInfo& info : m_plugins) {
        info.enabled = m_disabled.count(info.id) == 0U && (info.enabledByDefault || m_enabledExplicitly.count(info.id) != 0U);
    }
}

void PluginManager::LoadAll(const NativePluginCapabilityPolicy& policy) {
    // First, the ones that will not be opened at all.
    for (PluginInfo& info : m_plugins) {
        if (info.state != PluginState::Found) {
            continue;
        }
        if (!info.enabled) {
            info.state = PluginState::Disabled;
            info.reason = "Switched off for this project.";
        } else if (info.library.empty()) {
            info.state = PluginState::NoLibrary;
            info.reason = "plugin.json names no library for " + std::string(CurrentPlatform()) + ".";
        }
    }
    const auto find = [this](const std::string& id) -> PluginInfo* {
        for (PluginInfo& other : m_plugins) {
            if (other.id == id) {
                return &other;
            }
        }
        return nullptr;
    };
    // Then each plugin once everything it needs is loaded; one that needs something that is missing,
    // too old, switched off or failed is Failed with that reason. Rounds until nothing changes.
    bool progress = true;
    while (progress) {
        progress = false;
        for (PluginInfo& info : m_plugins) {
            if (info.state != PluginState::Found) {
                continue;
            }
            bool waiting = false;
            std::string blocked;
            for (const PluginDependency& dependency : info.dependencies) {
                const PluginInfo* needed = find(dependency.id);
                if (needed == nullptr) {
                    blocked = "Needs " + dependency.id + ", which is not installed.";
                } else if (VersionLess(needed->version, dependency.minimumVersion)) {
                    blocked = "Needs " + dependency.id + " " + VersionText(dependency.minimumVersion) + " or newer; this is " + VersionText(needed->version) + ".";
                } else if (needed->state == PluginState::Found) {
                    waiting = true;
                } else if (needed->state != PluginState::Loaded) {
                    blocked = "Needs " + dependency.id + ", which is " + (needed->state == PluginState::Disabled ? "switched off" : "not loaded") + ".";
                }
                if (!blocked.empty()) {
                    break;
                }
            }
            if (!blocked.empty()) {
                Failure(info, blocked);
                progress = true;
                continue;
            }
            if (waiting) {
                continue;
            }
            progress = true;
            const NativePluginLoadResult result = m_host.Load(info.library, policy, info.id);
            if (!result.IsLoaded()) {
                Failure(info, result.message.empty() ? "The library could not be loaded." : result.message);
                continue;
            }
            if (result.pluginId != info.id) {
                // The library is another plugin than its folder says: put it back and say so.
                static_cast<void>(m_host.Unload(result.pluginId));
                Failure(info, "The library declares the id " + result.pluginId + ", plugin.json says " + info.id + ".");
                continue;
            }
            info.state = PluginState::Loaded;
            info.reason.clear();
            if (const NativePluginManifest* manifest = m_registry.FindManifest(info.id)) {
                info.capabilityIds = manifest->capabilityIds;
            }
        }
    }
    // What is still waiting is waiting on itself: a cycle.
    for (PluginInfo& info : m_plugins) {
        if (info.state == PluginState::Found) {
            Failure(info, "Its dependencies need each other (a dependency cycle).");
        }
    }
}

std::string PluginManager::SlugOf(const std::string_view displayName) {
    std::string slug;
    bool pendingDash = false;
    for (const unsigned char c : displayName) {
        if (std::isalnum(c) != 0) {
            if (pendingDash && !slug.empty()) {
                slug += '-';
            }
            pendingDash = false;
            slug += static_cast<char>(std::tolower(c));
        } else {
            pendingDash = true;
        }
    }
    return slug.substr(0U, 40U);
}

PluginManager::CreateResult PluginManager::CreateSkeleton(const std::filesystem::path& root, const std::string_view displayName,
                                                          const std::string_view category, const std::string_view description) {
    CreateResult result;
    const std::string slug = SlugOf(displayName);
    if (slug.empty()) {
        result.message = "Give the plugin a name with at least one letter or digit.";
        return result;
    }
    const std::filesystem::path directory = root / slug;
    std::error_code error;
    if (std::filesystem::exists(directory, error)) {
        result.message = "A plugin folder named " + slug + " already exists.";
        return result;
    }
    std::filesystem::create_directories(directory, error);
    if (error) {
        result.message = "The plugin folder could not be made: " + error.message();
        return result;
    }
    nlohmann::json json;
    json["id"] = "local." + slug;
    json["displayName"] = std::string(displayName).substr(0U, 80U);
    json["version"] = "0.1.0";
    json["category"] = category.empty() ? std::string("Other") : std::string(category).substr(0U, 40U);
    json["description"] = std::string(description).substr(0U, 400U);
    json["libraries"] = nlohmann::json::object();
    std::ofstream stream(directory / "plugin.json", std::ios::trunc);
    stream << json.dump(2) << '\n';
    if (!stream) {
        std::filesystem::remove_all(directory, error);
        result.message = "plugin.json could not be written.";
        return result;
    }
    result.created = true;
    result.id = "local." + slug;
    result.directory = directory;
    return result;
}

bool PluginManager::SaveSettings() const {
    return !m_settingsFile.empty() && WriteDisabledIds(m_settingsFile, m_disabled, m_enabledExplicitly);
}

bool PluginManager::SetEnabled(const std::string_view id, const bool enabled) {
    PluginInfo* found = nullptr;
    for (PluginInfo& info : m_plugins) {
        if (info.id == id) {
            found = &info;
            break;
        }
    }
    if (found == nullptr) {
        return false;
    }
    found->enabled = enabled;
    // Kept as the exception to the plugin's own default: a plugin that is on by default is listed when it
    // is switched off; one that is off by default is listed when it is switched on.
    if (enabled) {
        m_disabled.erase(std::string(id));
        if (!found->enabledByDefault) {
            m_enabledExplicitly.insert(std::string(id));
        }
    } else {
        if (found->enabledByDefault) {
            m_disabled.insert(std::string(id));
        }
        m_enabledExplicitly.erase(std::string(id));
    }
    return true;
}

bool PluginManager::RestartNeeded() const noexcept {
    return std::any_of(m_plugins.begin(), m_plugins.end(), [](const PluginInfo& info) {
        return (info.enabled && info.state == PluginState::Disabled) || (!info.enabled && info.state == PluginState::Loaded);
    });
}

std::vector<std::string> PluginManager::DependentsOf(const std::string_view id) const {
    std::vector<std::string> ids;
    for (const PluginInfo& info : m_plugins) {
        if (std::any_of(info.dependencies.begin(), info.dependencies.end(), [&](const PluginDependency& d) { return d.id == id; })) {
            ids.push_back(info.id);
        }
    }
    return ids;
}

std::vector<std::string> PluginManager::PlanEnable(const std::string_view id) const {
    std::vector<std::string> order;
    if (Find(id) == nullptr) {
        return order;
    }
    std::set<std::string> visiting;
    // Dependencies first (depth first), each once; a plugin already on is left out.
    const auto visit = [&](const auto& self, const std::string& current) -> void {
        const PluginInfo* info = Find(current);
        if (info == nullptr || !visiting.insert(current).second) {
            return;
        }
        for (const PluginDependency& dependency : info->dependencies) {
            self(self, dependency.id);
        }
        if (!info->enabled) {
            order.push_back(current);
        }
    };
    visit(visit, std::string(id));
    return order;
}

std::vector<std::string> PluginManager::PlanDisable(const std::string_view id) const {
    std::vector<std::string> order;
    const PluginInfo* root = Find(id);
    if (root == nullptr) {
        return order;
    }
    std::set<std::string> visiting;
    // Dependents first (depth first), each once; a plugin already off is left out.
    const auto visit = [&](const auto& self, const std::string& current) -> void {
        if (!visiting.insert(current).second) {
            return;
        }
        for (const std::string& dependent : DependentsOf(current)) {
            self(self, dependent);
        }
        const PluginInfo* info = Find(current);
        if (info != nullptr && info->enabled) {
            order.push_back(current);
        }
    };
    visit(visit, std::string(id));
    return order;
}

const PluginInfo* PluginManager::Find(const std::string_view id) const noexcept {
    for (const PluginInfo& info : m_plugins) {
        if (info.id == id) {
            return &info;
        }
    }
    return nullptr;
}

} // namespace AE::Plugins
