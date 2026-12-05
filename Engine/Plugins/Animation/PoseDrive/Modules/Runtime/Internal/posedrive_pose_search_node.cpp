// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_pose_search_node.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <unordered_set>

namespace AE::PoseDrive {

namespace {

using Scene::AnimationExternalContext;
using Scene::AnimationExternalParameter;
using Scene::AnimationExternalPlayback;
using Scene::AnimationExternalValueKind;
using Scene::AnimationGraphNode;

constexpr std::string_view kBindPrefix = "bind.";

/// A node's settings, read from its parameter bag.
struct Settings final {
    std::string database;
    float searchInterval = 0.1F;
    float minimumImprovement = 0.1F;
    float minimumSwitch = 0.2F;
    float neighborhood = 0.2F;
    std::uint32_t candidates = 4U;
    float blend = 0.2F;
    float playbackSpeed = 1.0F;
    std::string requireTags;
    std::string requireAnyTags;
    std::string forbidTags;
    bool cache = true;
    std::uint32_t cacheCapacity = 0U;
    std::uint32_t cacheMaxAgeFrames = 0U;
    /// Channel id to the graph parameter that feeds it.
    std::vector<std::pair<std::string, std::string>> bindings;
};

[[nodiscard]] bool InRange(const float value, const float low, const float high) noexcept {
    return std::isfinite(value) && value >= low && value <= high;
}

/// Reads `node`'s parameters. Returns a problem, or empty on success.
[[nodiscard]] std::string ReadSettings(const AnimationGraphNode& node, const SearchSettings& defaults, Settings& out) {
    Settings settings;
    settings.cacheCapacity = defaults.cacheCapacity;
    settings.cacheMaxAgeFrames = defaults.cacheMaxAgeFrames;
    for (const AnimationExternalParameter& parameter : node.externalParameters) {
        const std::string& name = parameter.name;
        const bool isText = parameter.kind == AnimationExternalValueKind::Text;
        const bool isBool = parameter.kind == AnimationExternalValueKind::Bool;
        const auto needText = [&]() { return isText ? std::string{} : "\"" + name + "\" is text"; };
        const auto needFloat = [&](const float low, const float high) -> std::string {
            if (parameter.kind != AnimationExternalValueKind::Float) {
                return "\"" + name + "\" is a number";
            }
            return InRange(parameter.value, low, high) ? std::string{} : "\"" + name + "\" is outside " + std::to_string(low) + " to " + std::to_string(high);
        };
        std::string problem;
        if (name == "database") {
            problem = needText();
            settings.database = parameter.text;
        } else if (name == "searchInterval") {
            problem = needFloat(0.0F, 10.0F);
            settings.searchInterval = parameter.value;
        } else if (name == "minimumImprovement") {
            problem = needFloat(0.0F, 1.0F);
            settings.minimumImprovement = parameter.value;
        } else if (name == "minimumSwitch") {
            problem = needFloat(0.0F, 10.0F);
            settings.minimumSwitch = parameter.value;
        } else if (name == "neighborhood") {
            problem = needFloat(0.0F, 10.0F);
            settings.neighborhood = parameter.value;
        } else if (name == "candidates") {
            problem = needFloat(1.0F, static_cast<float>(Native::kMaximumNeighbours));
            settings.candidates = static_cast<std::uint32_t>(std::lround(parameter.value));
        } else if (name == "blend") {
            problem = needFloat(0.0F, 5.0F);
            settings.blend = parameter.value;
        } else if (name == "playbackSpeed") {
            problem = needFloat(0.01F, 16.0F);
            settings.playbackSpeed = parameter.value;
        } else if (name == "requireTags") {
            problem = needText();
            settings.requireTags = parameter.text;
        } else if (name == "requireAnyTags") {
            problem = needText();
            settings.requireAnyTags = parameter.text;
        } else if (name == "forbidTags") {
            problem = needText();
            settings.forbidTags = parameter.text;
        } else if (name == "cache") {
            problem = isBool ? std::string{} : "\"" + name + "\" is a switch";
            settings.cache = parameter.value >= 0.5F;
        } else if (name == "cacheCapacity") {
            problem = needFloat(0.0F, static_cast<float>(SearchSettings::kMaximumCacheCapacity));
            settings.cacheCapacity = static_cast<std::uint32_t>(std::lround(parameter.value));
        } else if (name == "cacheMaxAgeFrames") {
            problem = needFloat(0.0F, static_cast<float>(SearchSettings::kMaximumCacheAgeFrames));
            settings.cacheMaxAgeFrames = static_cast<std::uint32_t>(std::lround(parameter.value));
        } else if (name.rfind(kBindPrefix, 0U) == 0U && name.size() > kBindPrefix.size()) {
            problem = needText();
            if (problem.empty() && parameter.text.empty()) {
                problem = "\"" + name + "\" names no parameter";
            }
            settings.bindings.emplace_back(name.substr(kBindPrefix.size()), parameter.text);
        } else {
            problem = "there is no setting named \"" + name + "\"";
        }
        if (!problem.empty()) {
            return problem;
        }
    }
    if (settings.database.empty()) {
        return "the node needs a \"database\" setting";
    }
    out = std::move(settings);
    return {};
}

/// Splits "a, b,c" into names.
[[nodiscard]] std::vector<std::string> SplitNames(const std::string& text) {
    std::vector<std::string> names;
    std::string current;
    const auto flush = [&]() {
        const auto first = current.find_first_not_of(" \t");
        if (first != std::string::npos) {
            names.push_back(current.substr(first, current.find_last_not_of(" \t") - first + 1U));
        }
        current.clear();
    };
    for (const char c : text) {
        if (c == ',') {
            flush();
        } else {
            current.push_back(c);
        }
    }
    flush();
    return names;
}

/// A tag list as a mask over the schema's tags. A problem when a name is not one of them.
[[nodiscard]] std::string TagMask(const std::string& text, const PoseSchema& schema, std::uint32_t& mask) {
    mask = 0U;
    for (const std::string& name : SplitNames(text)) {
        const auto found = std::find(schema.tags.begin(), schema.tags.end(), name);
        if (found == schema.tags.end()) {
            return "the schema has no tag \"" + name + "\"";
        }
        mask |= 1U << static_cast<std::uint32_t>(found - schema.tags.begin());
    }
    return {};
}

/// Settings against what a database offers: tags and bindings must exist.
[[nodiscard]] std::string CheckAgainst(const Settings& settings, const LibraryEntry& entry) {
    const PoseSchema& schema = entry.database->Schema();
    std::uint32_t mask = 0U;
    for (const std::string* tags : {&settings.requireTags, &settings.requireAnyTags, &settings.forbidTags}) {
        if (std::string problem = TagMask(*tags, schema, mask); !problem.empty()) {
            return problem;
        }
    }
    for (const auto& [channel, parameter] : settings.bindings) {
        const bool exists = std::any_of(schema.channels.begin(), schema.channels.end(),
                                        [&](const FeatureChannel& c) { return c.id == channel; });
        if (!exists) {
            return "the schema has no channel \"" + channel + "\" to bind";
        }
        (void)parameter;
    }
    return {};
}

[[nodiscard]] const Scene::AnimationParameter* FindParameter(const std::vector<Scene::AnimationParameter>& parameters,
                                                             const std::string& name) {
    for (const Scene::AnimationParameter& parameter : parameters) {
        if (parameter.name == name) {
            return &parameter;
        }
    }
    return nullptr;
}

class Instance final : public PoseSearchInstance {
public:
    Instance(std::shared_ptr<PoseDatabaseLibrary> library, SearchSettings defaults, Settings settings)
        : m_library(std::move(library)), m_settings(std::move(settings)),
          m_cache(MakeCacheSettings(m_settings, defaults)) {}

    [[nodiscard]] std::unique_ptr<Scene::IAnimationExternalInstance> Clone() const override {
        return std::make_unique<Instance>(*this);
    }

    [[nodiscard]] const PoseSearchDecision& LastDecision() const noexcept override {
        return m_decision;
    }
    [[nodiscard]] std::uint64_t Searches() const noexcept override {
        return m_searches;
    }
    [[nodiscard]] std::uint64_t CacheHits() const noexcept override {
        return m_cache.Hits();
    }

    [[nodiscard]] std::string Explain() const override {
        if (m_decision.reason == PoseSearchReason::None) {
            return {};
        }
        std::string text{PoseSearchReasonName(m_decision.reason)};
        if (m_decision.row >= 0) {
            char buffer[160];
            std::snprintf(buffer, sizeof(buffer), ": %s at %.3f s", m_decision.clipId.c_str(), static_cast<double>(m_decision.timeSeconds));
            text += buffer;
        }
        if (m_decision.candidateCost >= 0.0F) {
            char buffer[96];
            std::snprintf(buffer, sizeof(buffer), " (candidate %.4f", static_cast<double>(m_decision.candidateCost));
            text += buffer;
            if (m_decision.currentCost >= 0.0F) {
                std::snprintf(buffer, sizeof(buffer), ", playing %.4f", static_cast<double>(m_decision.currentCost));
                text += buffer;
            }
            text += ")";
        }
        if (!m_decision.message.empty()) {
            text += " - " + m_decision.message;
        }
        return text;
    }

    [[nodiscard]] std::optional<AnimationExternalPlayback> Step(const AnimationExternalContext& context) override {
        ++m_frame;
        m_sinceSearch += context.deltaSeconds;
        m_sinceSwitch += context.deltaSeconds;

        const std::shared_ptr<const LibraryEntry> entry = m_library->Find(m_settings.database);
        if (entry == nullptr) {
            Decide(PoseSearchReason::NoDatabase, "the database \"" + m_settings.database + "\" is not loaded");
            return std::nullopt;
        }
        if (entry != m_entry) {
            m_entry = entry;
            m_cache.Clear();
            m_sinceSearch = m_settings.searchInterval;   // search at once against the new database
            if (std::string problem = Prepare(*entry); !problem.empty()) {
                m_prepared = false;
                Decide(PoseSearchReason::InvalidSettings, problem);
                return std::nullopt;
            }
            m_prepared = true;
        }
        if (!m_prepared) {
            return std::nullopt;
        }

        const PoseDatabase& database = *entry->database;
        // What is playing, as a row of this database (if it is one of its clips).
        std::int32_t playingClip = -1;
        std::int64_t playingRow = -1;
        bool clipEnded = false;
        if (context.playing) {
            playingClip = entry->ClipOf(context.playingClip);
            if (playingClip >= 0) {
                const std::uint32_t clip = static_cast<std::uint32_t>(playingClip);
                playingRow = entry->NearestRow(clip, context.playingTimeSeconds);
                if (playingRow >= 0 && !database.Clips()[clip].looping) {
                    const double lastTime = static_cast<double>(database.Sample(entry->clipEndRow[clip] - 1U).time);
                    clipEnded = context.playingTimeSeconds > lastTime + 1.0 / static_cast<double>(database.Schema().sampleRate);
                }
            }
        }
        const bool mustSearch = !context.playing || playingRow < 0 || clipEnded;
        if (!mustSearch && m_sinceSearch < m_settings.searchInterval) {
            return std::nullopt;
        }
        m_sinceSearch = 0.0F;
        ++m_searches;

        // The query: the playing pose's own values, overridden where the graph supplies some.
        std::vector<float> query(database.Dimensions(), 0.0F);
        if (playingRow >= 0) {
            if (!database.ReadRow(static_cast<std::uint32_t>(playingRow), query)) {
                Decide(PoseSearchReason::InvalidSettings, "the playing row could not be read");
                return std::nullopt;
            }
        }
        std::string notes;
        FillBound(*entry, context, query, notes);

        float currentCost = -1.0F;
        if (playingRow >= 0) {
            std::vector<float> row(database.Dimensions());
            if (database.ReadRow(static_cast<std::uint32_t>(playingRow), row)) {
                float sum = 0.0F;
                for (std::size_t i = 0U; i < row.size(); ++i) {
                    const float d = query[i] - row[i];
                    sum += d * d;
                }
                currentCost = sum;
            }
        }

        std::array<SearchHit, Native::kMaximumNeighbours> hits{};
        SearchQuery request;
        request.features = query;
        request.k = m_settings.candidates;
        request.filter = m_filter;
        request.normalized = true;
        const SearchOutcome outcome = m_cache.Search(database, request, hits, m_frame);
        if (!outcome.IsOk()) {
            Decide(PoseSearchReason::InvalidSettings, outcome.message);
            return std::nullopt;
        }

        // The best candidate that is not just the pose already playing.
        const SearchHit* best = nullptr;
        std::uint32_t considered = 0U;
        bool skippedNeighbor = false;
        for (std::uint32_t i = 0U; i < outcome.found; ++i) {
            const SearchHit& hit = hits[i];
            ++considered;
            const DatabaseSample sample = database.Sample(hit.row);
            const bool nearPlaying = playingClip >= 0 && static_cast<std::int32_t>(sample.clip) == playingClip &&
                                     std::fabs(static_cast<double>(sample.time) - context.playingTimeSeconds) <=
                                         static_cast<double>(m_settings.neighborhood);
            if (nearPlaying) {
                skippedNeighbor = true;
                continue;
            }
            best = &hit;
            break;
        }

        PoseSearchDecision decision;
        decision.currentCost = currentCost;
        decision.candidatesConsidered = considered;
        decision.rowsEvaluated = outcome.stats.rowsEvaluated;
        decision.fromCache = outcome.fromCache;
        decision.message = notes;
        if (outcome.found == 0U) {
            decision.reason = PoseSearchReason::NoCandidate;
            m_decision = std::move(decision);
            return std::nullopt;
        }
        if (best == nullptr) {
            decision.reason = skippedNeighbor ? PoseSearchReason::AlreadyBest : PoseSearchReason::NoCandidate;
            decision.row = playingRow;
            m_decision = std::move(decision);
            return std::nullopt;
        }
        decision.candidateCost = best->distance;

        bool take = false;
        if (!context.playing || playingRow < 0) {
            decision.reason = PoseSearchReason::Initial;
            take = true;
        } else if (clipEnded) {
            decision.reason = PoseSearchReason::ClipEnded;
            take = true;
        } else if (m_sinceSwitch >= m_settings.minimumSwitch &&
                   best->distance < currentCost * (1.0F - m_settings.minimumImprovement)) {
            decision.reason = PoseSearchReason::BetterMatch;
            take = true;
        } else {
            decision.reason = PoseSearchReason::KeepCurrent;
            decision.row = playingRow;
        }
        if (!take) {
            m_decision = std::move(decision);
            return std::nullopt;
        }

        const DatabaseSample sample = database.Sample(best->row);
        decision.row = best->row;
        decision.clipId = database.Clips()[sample.clip].id;
        decision.timeSeconds = sample.time;
        decision.switched = true;
        m_decision = std::move(decision);
        m_sinceSwitch = 0.0F;

        AnimationExternalPlayback playback;
        playback.clip = entry->clipGuids[sample.clip];
        playback.timeSeconds = static_cast<double>(sample.time);
        playback.speed = m_settings.playbackSpeed;
        playback.loop = database.Clips()[sample.clip].looping;
        playback.fadeSeconds = context.playing ? m_settings.blend : 0.0F;
        return playback;
    }

private:
    [[nodiscard]] static SearchSettings MakeCacheSettings(const Settings& settings, const SearchSettings& defaults) {
        SearchSettings cache = defaults;
        cache.cacheCapacity = settings.cache ? settings.cacheCapacity : 0U;
        cache.cacheMaxAgeFrames = settings.cacheMaxAgeFrames;
        return cache;
    }

    void Decide(const PoseSearchReason reason, std::string message) {
        m_decision = PoseSearchDecision{};
        m_decision.reason = reason;
        m_decision.message = std::move(message);
    }

    /// Resolves the tag filter and checks the bindings against a database.
    [[nodiscard]] std::string Prepare(const LibraryEntry& entry) {
        if (std::string problem = CheckAgainst(m_settings, entry); !problem.empty()) {
            return problem;
        }
        const PoseSchema& schema = entry.database->Schema();
        std::uint32_t mask = 0U;
        m_filter = Native::SearchFilter{};
        (void)TagMask(m_settings.requireTags, schema, mask);
        m_filter.requireAll = mask;
        (void)TagMask(m_settings.requireAnyTags, schema, mask);
        m_filter.requireAny = mask;
        (void)TagMask(m_settings.forbidTags, schema, mask);
        m_filter.forbid = mask;
        return {};
    }

    /// Overwrites the query's dimensions for every bound block whose parameter the graph has.
    void FillBound(const LibraryEntry& entry, const AnimationExternalContext& context, std::vector<float>& query,
                   std::string& notes) const {
        const PoseDatabase& database = *entry.database;
        for (const auto& [channel, binding] : m_settings.bindings) {
            for (const ChannelSpan& span : entry.spans) {
                if (span.channelId != channel) {
                    continue;
                }
                const std::string name = span.offsetCount > 1U ? binding + "." + std::to_string(span.offsetIndex) : binding;
                const Scene::AnimationParameter* parameter = FindParameter(context.parameters, name);
                if (parameter == nullptr || parameter->type != Scene::AnimationParameterType::Vector3) {
                    notes += (notes.empty() ? "" : "; ") + std::string{"no Vector3 parameter \""} + name + "\"";
                    continue;
                }
                const bool planar = span.kind == ChannelKind::TrajectoryPosition || span.kind == ChannelKind::TrajectoryFacing;
                const std::array<float, 3> raw = planar ? std::array<float, 3>{parameter->vector.x, parameter->vector.z, 0.0F}
                                                        : std::array<float, 3>{parameter->vector.x, parameter->vector.y, parameter->vector.z};
                for (std::uint32_t d = 0U; d < span.dimensions; ++d) {
                    const std::uint32_t at = span.firstDimension + d;
                    const DatabaseDimension dimension = database.Dimension(at);
                    query[at] = ((raw[d] - dimension.mean) / dimension.std) * dimension.weight;
                }
            }
        }
    }

    std::shared_ptr<PoseDatabaseLibrary> m_library;
    Settings m_settings;
    SearchCache m_cache;
    std::shared_ptr<const LibraryEntry> m_entry;
    Native::SearchFilter m_filter;
    bool m_prepared = false;
    std::uint64_t m_frame = 0U;
    std::uint64_t m_searches = 0U;
    float m_sinceSearch = 0.0F;
    float m_sinceSwitch = 1.0e6F;
    PoseSearchDecision m_decision;
};

} // namespace

std::string_view PoseSearchReasonName(const PoseSearchReason reason) noexcept {
    switch (reason) {
    case PoseSearchReason::None:
        return "none";
    case PoseSearchReason::Initial:
        return "initial pose";
    case PoseSearchReason::ClipEnded:
        return "clip ended";
    case PoseSearchReason::BetterMatch:
        return "better match";
    case PoseSearchReason::KeepCurrent:
        return "keeping the playing pose";
    case PoseSearchReason::AlreadyBest:
        return "the playing pose is the best match";
    case PoseSearchReason::NoCandidate:
        return "no candidate passed the filter";
    case PoseSearchReason::NoDatabase:
        return "no database";
    case PoseSearchReason::InvalidSettings:
        return "invalid settings";
    }
    return "?";
}

PoseSearchNodeType::PoseSearchNodeType(std::shared_ptr<PoseDatabaseLibrary> library, SearchSettings defaults)
    : m_library(std::move(library)), m_defaults(defaults) {}

std::string_view PoseSearchNodeType::TypeName() const noexcept {
    return kPoseSearchNodeType;
}

std::string PoseSearchNodeType::Validate(const AnimationGraphNode& node) const {
    Settings settings;
    if (std::string problem = ReadSettings(node, m_defaults, settings); !problem.empty()) {
        return problem;
    }
    // Names that cannot be checked until the database is loaded are not an error before that.
    if (const std::shared_ptr<const LibraryEntry> entry = m_library->Find(settings.database); entry != nullptr) {
        return CheckAgainst(settings, *entry);
    }
    return {};
}

std::unique_ptr<Scene::IAnimationExternalNodeInstance> PoseSearchNodeType::Create(const AnimationGraphNode& node) const {
    Settings settings;
    if (!ReadSettings(node, m_defaults, settings).empty()) {
        return nullptr;
    }
    return std::make_unique<Instance>(m_library, m_defaults, std::move(settings));
}

bool RegisterPoseSearchNode(Scene::AnimationExternalNodeRegistry& registry, std::shared_ptr<PoseDatabaseLibrary> library,
                            const SearchSettings& defaults) {
    if (library == nullptr) {
        return false;
    }
    return registry.Register(std::make_shared<PoseSearchNodeType>(std::move(library), defaults));
}

bool UnregisterPoseSearchNode(Scene::AnimationExternalNodeRegistry& registry) {
    return registry.Unregister(kPoseSearchNodeType);
}

const PoseSearchInstance* FindPoseSearchInstance(const Scene::AnimationGraphComponent& tree, const std::uint32_t nodeId) {
    for (std::size_t index = 0U; index < tree.nodes.size() && index < tree.nodeStates.size(); ++index) {
        if (tree.nodes[index].id == nodeId && tree.nodes[index].kind == Scene::AnimationGraphNodeKind::External) {
            return dynamic_cast<const PoseSearchInstance*>(tree.nodeStates[index].external.Get());
        }
    }
    return nullptr;
}

} // namespace AE::PoseDrive
