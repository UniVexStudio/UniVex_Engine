// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// The settings inside each Animation Graph node, Godot style in the blueprint look: what one tunes
// most, right on the node - the clip and its loop and speed, a blend's weight (or the parameter
// that drives it), a one-shot's trigger - so the graph reads and edits without a side trip.

#include "editor_anim_graph_panel.h"

#include "animation_graph_editing.h"
#include "model_animations.h"
#include "i_asset_database.h"
#include "i_project_file_index.h"
#include "skeleton_3d.h"
#include "motion_montage_asset.h"
#include "montage_library_asset.h"
#include "montage_sequencer_component.h"

#include "prism/Containers.h"
#include "prism/Controls.h"
#include "prism/Layouts.h"
#include "prism/TextInput.h"
#include "prism/Theme.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace AE::Editor {
namespace {

using Kind = Scene::AnimationGraphNodeKind;
using ParamType = Scene::AnimationParameterType;

constexpr float kRow = 25.0F;

[[nodiscard]] std::size_t BodyRows(const Kind kind) noexcept {
    switch (kind) {
        case Kind::Output: return 0U;
        case Kind::Slot: return 2U;
        case Kind::StateMachine: return 3U;
        case Kind::BlendSpace1D: return 3U;
        case Kind::Clip:
        case Kind::OneShot: return 3U;
        case Kind::Blend2:
        case Kind::Additive:
        case Kind::LayeredBlend:
        case Kind::TimeScale:
        case Kind::TimeSeek: return 2U;
        case Kind::Select: return 4U;
        case Kind::BlendSpace2D: return 6U;
        case Kind::BlendByBool: return 2U;
        case Kind::SavePose:
        case Kind::UsePose:
        case Kind::External: return 1U;
        case Kind::TwoBoneIK: return 7U;
        case Kind::LookAt:
        case Kind::ModifyBone: return 6U;
    }
    return 0U;
}

/// One labelled row of a node's settings.
[[nodiscard]] prism::Ref<prism::Widget> Row(const std::string& label, const prism::Ref<prism::Widget>& control) {
    auto row = prism::hbox(4.0F);
    auto text = prism::make<prism::Label>(label, prism::FontRole::Small);
    text->setColor(prism::ThemeColor(&prism::Theme::textDim));
    auto textBox = prism::make<prism::SizeBox>();
    textBox->setWidthOverride(52.0F);
    textBox->setContent(text);
    row->add(textBox, prism::Slot{0.0F, {}, prism::HAlign::Left, prism::VAlign::Center});
    row->add(control, prism::Slot{1.0F, {}, prism::HAlign::Fill, prism::VAlign::Center});
    auto sized = prism::make<prism::SizeBox>();
    sized->setHeightOverride(kRow - 3.0F);
    sized->setContent(row);
    return sized;
}

} // namespace

float EditorAnimGraphPanel::BodyHeight(const Node& node) {
    const std::size_t rows = BodyRows(node.kind);
    return rows == 0U ? 0.0F : static_cast<float>(rows) * kRow + 8.0F;
}

std::string EditorAnimGraphPanel::Summary(const Node& node) {
    char text[96];
    switch (node.kind) {
        case Kind::Clip:
            std::snprintf(text, sizeof(text), "%s  x%.2f", node.loop ? "loop" : "once", static_cast<double>(node.speed));
            return text;
        case Kind::Blend2:
        case Kind::Additive:
        case Kind::LayeredBlend:
        case Kind::BlendSpace1D:
            if (!node.parameter.empty()) {
                return "by " + node.parameter;
            }
            std::snprintf(text, sizeof(text), "at %.2f", static_cast<double>(node.value));
            return text;
        case Kind::BlendSpace2D:
            return "by " + (node.parameter.empty() ? std::string{"x"} : node.parameter) + ", " +
                   (node.parameterY.empty() ? std::string{"y"} : node.parameterY);
        case Kind::OneShot: return node.parameter.empty() ? std::string{"never fires"} : "on " + node.parameter;
        case Kind::TimeScale:
            if (!node.parameter.empty()) {
                return "rate " + node.parameter;
            }
            std::snprintf(text, sizeof(text), "x%.2f", static_cast<double>(node.speed));
            return text;
        case Kind::TimeSeek:
            std::snprintf(text, sizeof(text), "to %.2fs", static_cast<double>(node.value));
            return text + (node.parameter.empty() ? std::string{} : " on " + node.parameter);
        case Kind::Select:
            if (!node.parameter.empty()) {
                return "by " + node.parameter;
            }
            return "option " + std::to_string(std::lround(node.value));
        case Kind::StateMachine: return std::to_string(node.inputs.size()) + " states, " + std::to_string(node.transitions.size()) + " transitions";
        case Kind::Slot: return "slot " + node.parameter;
        case Kind::TwoBoneIK: return node.bones.size() == 3U ? node.bones[0] + " > " + node.bones[2] : std::string{};
        case Kind::ModifyBone:
        case Kind::LookAt: return node.bones.empty() ? std::string{} : node.bones.front();
        case Kind::BlendByBool: return node.parameter.empty() ? std::string{} : "by " + node.parameter;
        case Kind::SavePose:
        case Kind::UsePose: return node.poseName;
        case Kind::External: return node.externalType;
        case Kind::Output: return {};
    }
    return {};
}

std::vector<std::string> EditorAnimGraphPanel::ParameterNames(const std::initializer_list<ParamType> types) const {
    std::vector<std::string> names;
    if (const Graph* graph = GraphPtr()) {
        for (const Scene::AnimationParameter& parameter : graph->parameters) {
            if (std::find(types.begin(), types.end(), parameter.type) != types.end()) {
                names.push_back(parameter.name);
            }
        }
    }
    return names;
}

std::vector<Asset::AssetGuid> EditorAnimGraphPanel::ClipChoices() const {
    // The linked AnimationSequencer's clips first (its clip and its library's), then every other
    // clip in the project, so a new graph can use any animation at once.
    std::vector<Asset::AssetGuid> clips = m_editor.GetSequencerClips(m_editor.ResolveActiveSequencerForGraph(m_view.tree));
    // The project's clips, listed again only when the project's files change (a project may hold
    // thousands, and this is asked for every clip picker drawn).
    Asset::IProjectFileIndex& index = m_editor.m_services->GetProjectFileIndex();
    const auto now = std::chrono::steady_clock::now();
    if (!m_projectClipsValid || now - m_projectClipsAt > std::chrono::seconds(2)) {
        m_projectClipsAt = now;
        const Asset::ProjectFileSnapshot snapshot = index.GetSnapshot();
        Asset::IAssetDatabase& database = m_editor.m_services->GetAssetDatabase();
        std::vector<std::filesystem::path> project;
        for (const Asset::ProjectFileEntry& entry : snapshot.entries) {
            if (entry.kind != Asset::ProjectFileEntryKind::Directory && entry.relativePath.extension() == ".aeanim") {
                project.push_back(snapshot.contentRoot / entry.relativePath);
            }
        }
        std::ranges::sort(project);
        // And the takes kept inside the project's models.
        for (const Asset::AssetRecord& record : database.GetRegisteredAssets()) {
            std::filesystem::path model;
            std::string take;
            if (Asset::SplitEmbeddedClipPath(record.path, model, take)) {
                project.push_back(record.path);
            }
        }
        m_projectClips.clear();
        for (const std::filesystem::path& path : project) {
            const Asset::AssetGuid guid = database.Register(path);
            if (guid != Asset::AssetGuid{}) {
                m_projectClips.push_back(guid);
            }
        }
        m_projectClipsValid = true;
    }
    for (const Asset::AssetGuid guid : m_projectClips) {
        if (std::ranges::find(clips, guid) == clips.end()) {
            clips.push_back(guid);
        }
    }
    return clips;
}

std::vector<Scene::Entity> EditorAnimGraphPanel::MontageSequencers() const {
    const Scene::IEntityManager& em = m_editor.m_services->GetEntityManager();
    const Graph* graph = GraphPtr();
    if (graph != nullptr && graph->montageSequencer != Scene::kInvalidEntity && em.IsAlive(graph->montageSequencer) &&
        em.HasComponent<Scene::MontageSequencerComponent>(graph->montageSequencer)) {
        return {graph->montageSequencer};
    }
    std::vector<Scene::Entity> players;
    for (const Scene::Entity object : m_editor.CollectEntityEditorObjects()) {
        if (em.HasComponent<Scene::MontageSequencerComponent>(object)) {
            players.push_back(object);
        }
    }
    return players;
}

std::vector<std::string> EditorAnimGraphPanel::MontagesOnSlot(const std::string& slot) const {
    const Scene::IEntityManager& em = m_editor.m_services->GetEntityManager();
    Asset::IAssetDatabase& database = m_editor.m_services->GetAssetDatabase();
    std::vector<std::string> names;
    const auto consider = [&](const Asset::AssetGuid guid) {
        if (guid == Asset::AssetGuid{}) {
            return;
        }
        auto found = m_montageSlots.find(guid.value);
        if (found == m_montageSlots.end()) {
            Asset::MotionMontageAsset montage;
            const std::filesystem::path path = database.Resolve(guid);
            found = m_montageSlots.emplace(guid.value, !path.empty() && Asset::LoadMotionMontageAsset(path, montage) ? montage.slot : std::string{}).first;
        }
        const std::string name = database.Resolve(guid).stem().string();
        if (found->second == slot && std::ranges::find(names, name) == names.end()) {
            names.push_back(name);
        }
    };
    for (const Scene::Entity player : MontageSequencers()) {
        const auto& component = em.GetComponent<Scene::MontageSequencerComponent>(player);
        for (std::size_t i = 0U; i < 8U; ++i) {
            consider(component.MontageAt(i));
        }
        if (component.libraryRef != Asset::AssetGuid{}) {
            Asset::MontageLibraryAsset library;
            const std::filesystem::path path = database.Resolve(component.libraryRef);
            if (!path.empty() && Asset::LoadMontageLibraryAsset(path, library)) {
                for (const Asset::MontageLibraryEntry& entry : library.entries) {
                    consider(entry.montage);
                }
            }
        }
    }
    return names;
}

namespace {

/// The parameter that moves an axis of a Blend Space and which component of it: a Vector3 drives both axes (x, y),
/// a Float drives its own axis. Empty name: the node's own value.
struct AxisBinding final {
    std::string parameter;
    int component = -1;
};

[[nodiscard]] AxisBinding BindingOf(const Scene::AnimationGraphComponent& graph, const Scene::AnimationGraphNode& node, const bool y) {
    const bool vector = node.kind == Scene::AnimationGraphNodeKind::BlendSpace2D &&
                        std::ranges::any_of(graph.parameters, [&node](const Scene::AnimationParameter& p) {
                            return p.name == node.parameter && p.type == Scene::AnimationParameterType::Vector3;
                        });
    if (vector) {
        return {node.parameter, y ? 1 : 0};
    }
    return {y ? node.parameterY : node.parameter, -1};
}

} // namespace

float EditorAnimGraphPanel::AxisValue(const Graph& graph, const Node& node, const bool y) const {
    const AxisBinding binding = BindingOf(graph, node, y);
    if (!binding.parameter.empty()) {
        for (const Scene::AnimationParameter& p : graph.parameters) {
            if (p.name == binding.parameter) {
                if (p.type == Scene::AnimationParameterType::Vector3) {
                    return binding.component == 1 ? p.vector.y : p.vector.x;
                }
                return p.value;
            }
        }
    }
    return y ? node.valueY : node.value;
}

prism::Ref<prism::NumberField> EditorAnimGraphPanel::AxisField(const Node& node, const bool y, const bool side) {
    const Graph* graph = GraphPtr();
    const std::uint32_t id = node.id;
    const float lo = y ? node.areaMin.y : node.areaMin.x;
    const float hi = y ? node.areaMax.y : node.areaMax.x;
    const float low = std::min(lo, hi);
    const float high = std::max(lo, hi);
    const AxisBinding binding = graph != nullptr ? BindingOf(*graph, node, y) : AxisBinding{};
    std::optional<std::size_t> bound;
    if (graph != nullptr && !binding.parameter.empty()) {
        for (std::size_t i = 0U; i < graph->parameters.size(); ++i) {
            if (graph->parameters[i].name == binding.parameter) {
                bound = i;
            }
        }
    }
    auto field = prism::make<prism::NumberField>(graph != nullptr ? AxisValue(*graph, node, y) : 0.0F, std::max(0.001F, (high - low) / 200.0F), 2);
    field->setRange(low, high);
    field->setTooltip(bound.has_value() ? "Drives the parameter " + binding.parameter + " (a script sets it in game); the red cross follows"
                                        : "Where the red cross is; type a number or drag");
    const int component = binding.component;
    field->onChange = [this, id, bound, y, component](const float v) {
        if (bound.has_value()) {
            LiveParameter(*bound, v, component);
        } else {
            LiveNode(id, [v, y](Node& n) { (y ? n.valueY : n.value) = v; });
        }
    };
    field->onCommit = [this](float) { CommitLive(); };
    m_axisLive.push_back(AxisLive{id, y, side, field});
    return field;
}

prism::Ref<prism::Widget> EditorAnimGraphPanel::BuildBody(const Node& node) {
    auto body = prism::vbox(3.0F);
    const std::uint32_t id = node.id;
    const Graph* graph = GraphPtr();

    // "Fixed value" or one of the graph's parameters of these types; picking one drives the setting.
    const auto parameterCombo = [this, id](const std::string& current, const std::initializer_list<ParamType> types, const bool y) {
        std::vector<std::string> names = ParameterNames(types);
        std::vector<std::string> items{"Fixed value"};
        int selected = 0;
        for (std::size_t i = 0U; i < names.size(); ++i) {
            items.push_back(names[i]);
            if (names[i] == current) {
                selected = static_cast<int>(i) + 1;
            }
        }
        if (!current.empty() && selected == 0) {
            items.push_back(current + " (missing)");
            selected = static_cast<int>(items.size()) - 1;
            names.push_back(current);
        }
        auto combo = prism::make<prism::ComboBox>(items, selected);
        combo->onChange = [this, id, names, y](const int i) {
            const std::string picked = i <= 0 ? std::string{} : names[static_cast<std::size_t>(i - 1)];
            EditNode(id, [&picked, y](Node& n) { (y ? n.parameterY : n.parameter) = picked; });
        };
        return combo;
    };
    // A value slider: the node's own value, or - when a parameter drives it - that parameter's.
    const auto valueSlider = [this, id, graph](const float lo, const float hi, const float own, const std::string& parameter, const bool y) {
        std::optional<std::size_t> bound;
        int axis = -1;   // a Vector3 parameter: x drives X, y drives Y
        float value = own;
        if (graph != nullptr && !parameter.empty()) {
            for (std::size_t i = 0U; i < graph->parameters.size(); ++i) {
                if (graph->parameters[i].name == parameter) {
                    bound = i;
                    const Scene::AnimationParameter& p = graph->parameters[i];
                    if (p.type == ParamType::Vector3) {
                        axis = y ? 1 : 0;
                        value = y ? p.vector.y : p.vector.x;
                    } else {
                        value = p.value;
                    }
                }
            }
        }
        auto slider = prism::make<prism::Slider>(lo, hi, std::clamp(value, lo, hi));
        slider->setDecimals(2);
        if (bound.has_value()) {
            slider->setTooltip("Drives the parameter " + parameter + " (a script sets it in game)");
        }
        slider->onChange = [this, id, bound, y, axis](const float v) {
            if (bound.has_value()) {
                LiveParameter(*bound, v, axis);
            } else {
                LiveNode(id, [v, y](Node& n) { (y ? n.valueY : n.value) = v; });
            }
        };
        slider->onCommit = [this](float) { CommitLive(); };
        return slider;
    };
    // A number that is the node's parameter's value when one drives it (Speed, Rate), else the node's own.
    const auto drivenNumber = [this, id, graph](const float own, const std::string& parameter, const float step, const float lo,
                                                const float hi, const char* suffix, const std::function<void(Node&, float)>& set) {
        std::optional<std::size_t> bound;
        float value = own;
        if (graph != nullptr && !parameter.empty()) {
            for (std::size_t i = 0U; i < graph->parameters.size(); ++i) {
                if (graph->parameters[i].name == parameter && graph->parameters[i].type == ParamType::Float) {
                    bound = i;
                    value = graph->parameters[i].value;
                }
            }
        }
        auto field = prism::make<prism::NumberField>(value, step, 2);
        field->setRange(lo, hi);
        if (suffix != nullptr) {
            field->setSuffix(suffix);
        }
        if (bound.has_value()) {
            field->setTooltip("The parameter " + parameter);
        }
        field->onChange = [this, id, set, bound](const float v) {
            if (bound.has_value()) {
                LiveParameter(*bound, v);
            } else {
                LiveNode(id, [&set, v](Node& n) { set(n, v); });
            }
        };
        field->onCommit = [this](float) { CommitLive(); };
        return field;
    };
    const auto number = [this, id](const float value, const float step, const float lo, const float hi, const char* suffix,
                                   const std::function<void(Node&, float)>& set) {
        auto field = prism::make<prism::NumberField>(value, step, 2);
        field->setRange(lo, hi);
        if (suffix != nullptr) {
            field->setSuffix(suffix);
        }
        field->onChange = [this, id, set](const float v) { LiveNode(id, [&set, v](Node& n) { set(n, v); }); };
        field->onCommit = [this](float) { CommitLive(); };
        return field;
    };
    const auto check = [this, id](const std::string& label, const bool on, const std::function<void(Node&, bool)>& set) {
        auto box = prism::make<prism::CheckBox>(label, on);
        box->onChange = [this, id, set](const bool v) { EditNode(id, [&set, v](Node& n) { set(n, v); }); };
        return box;
    };
    const auto open = [this, id](const std::string& label) {
        auto button = prism::make<prism::Button>(label, prism::Icon::ChevronRight, prism::ButtonStyle::Default);
        button->setTooltip("Open it in its own view (or double-click the node)");
        button->onClick = [this, id] { OpenFocus(id); };
        return button;
    };
    const auto pair = [](const prism::Ref<prism::Widget>& a, const prism::Ref<prism::Widget>& b) {
        auto row = prism::hbox(4.0F);
        row->add(a, prism::Slot{1.0F, {}, prism::HAlign::Fill, prism::VAlign::Center});
        row->add(b, prism::Slot{0.0F, {}, prism::HAlign::Left, prism::VAlign::Center});
        return row;
    };

    switch (node.kind) {
        case Kind::Output: break;
        case Kind::Clip: {
            const std::vector<Asset::AssetGuid> clips = ClipChoices();
            std::vector<Asset::AssetGuid> choices{Asset::AssetGuid{}};
            std::vector<std::string> names{"None"};
            int selected = 0;
            if (node.clip != Asset::AssetGuid{} && std::ranges::find(clips, node.clip) == clips.end()) {
                // Picked before, but not one of the sequencer's: shown so, until it is replaced.
                choices.push_back(node.clip);
                const std::string& name = m_editor.AnimationClipName(node.clip);
                names.push_back(name.empty() ? std::string{"?"} : name);
            }
            for (const Asset::AssetGuid guid : clips) {
                choices.push_back(guid);
                names.push_back(m_editor.AnimationClipName(guid));
            }
            for (std::size_t i = 0U; i < choices.size(); ++i) {
                if (choices[i] == node.clip) {
                    selected = static_cast<int>(i);
                }
            }
            auto combo = prism::make<prism::ComboBox>(names, selected);
            combo->onChange = [this, id, choices](const int i) {
                if (i >= 0 && static_cast<std::size_t>(i) < choices.size()) {
                    const Asset::AssetGuid clip = choices[static_cast<std::size_t>(i)];
                    EditNode(id, [clip](Node& n) { n.clip = clip; });
                }
            };
            body->add(Row("Clip", combo));
            body->add(Row("Speed", pair(drivenNumber(node.speed, node.parameter, 0.01F, -10.0F, 10.0F, "x", [](Node& n, const float v) { n.speed = v; }),
                                           check("Loop", node.loop, [](Node& n, const bool v) { n.loop = v; }))));
            body->add(Row("Start", number(node.startSeconds, 0.01F, 0.0F, 3600.0F, " s", [](Node& n, const float v) { n.startSeconds = v; })));
            break;
        }
        case Kind::Blend2:
        case Kind::Additive:
        case Kind::LayeredBlend: {
            body->add(Row(node.kind == Kind::Additive ? "Amount" : "Weight", valueSlider(0.0F, 1.0F, node.value, node.parameter, false)));
            auto by = parameterCombo(node.parameter, {ParamType::Float}, false);
            // Every kind that mixes two poses can keep them in step (the heaviest leads).
            auto sync = check("Sync", node.sync, [](Node& n, const bool v) { n.sync = v; });
            sync->setTooltip("Keep the two in step: the heavier one leads, the other plays at its phase");
            body->add(Row("By", pair(by, sync)));
            break;
        }
        case Kind::BlendSpace1D:
            body->add(Row("X", AxisField(node, false, false)));
            body->add(Row("By", parameterCombo(node.parameter, {ParamType::Float}, false)));
            body->add(Row("", open("Open Blend Space")));
            break;
        case Kind::BlendSpace2D: {
            // One Vector3 parameter (x, y) drives both axes; or a Float for each.
            const bool vector = graph != nullptr && std::ranges::any_of(graph->parameters, [&node](const Scene::AnimationParameter& p) {
                return p.name == node.parameter && p.type == ParamType::Vector3;
            });
            body->add(Row("X", AxisField(node, false, false)));
            body->add(Row("Y", AxisField(node, true, false)));
            body->add(Row(vector ? "By" : "X by", parameterCombo(node.parameter, {ParamType::Vector3, ParamType::Float}, false)));
            if (vector) {
                auto same = prism::make<prism::Label>("", prism::FontRole::Small);
                body->add(Row("", same));
            } else {
                body->add(Row("Y by", parameterCombo(node.parameterY, {ParamType::Float}, true)));
            }
            auto mode = prism::make<prism::ComboBox>(std::vector<std::string>{"Blend", "Nearest", "Nearest, in step"},
                                                     static_cast<int>(node.blendMode));
            mode->onChange = [this, id](const int i) {
                EditNode(id, [i](Node& n) { n.blendMode = static_cast<Scene::AnimationBlendMode>(std::clamp(i, 0, 2)); });
            };
            body->add(Row("Mode", mode));
            body->add(Row("", open("Open Blend Space")));
            break;
        }
        case Kind::OneShot:
            body->add(Row("Fire on", parameterCombo(node.parameter, {ParamType::Trigger, ParamType::Bool}, false)));
            body->add(Row("Fade", pair(number(node.fadeSeconds, 0.01F, 0.0F, 5.0F, " s in", [](Node& n, const float v) { n.fadeSeconds = v; }),
                                          number(node.fadeOutSeconds < 0.0F ? node.fadeSeconds : node.fadeOutSeconds, 0.01F, 0.0F, 5.0F, " s out",
                                                 [](Node& n, const float v) { n.fadeOutSeconds = v; }))));
            body->add(Row("Repeat", pair(check("Auto", node.autoRestart, [](Node& n, const bool v) { n.autoRestart = v; }),
                                            number(node.autoRestartDelaySeconds, 0.01F, 0.0F, 60.0F, " s",
                                                   [](Node& n, const float v) { n.autoRestartDelaySeconds = v; }))));
            break;
        case Kind::TimeScale:
            body->add(Row("Rate", drivenNumber(node.speed, node.parameter, 0.01F, -10.0F, 10.0F, "x", [](Node& n, const float v) { n.speed = v; })));
            body->add(Row("By", parameterCombo(node.parameter, {ParamType::Float}, false)));
            break;
        case Kind::TimeSeek:
            body->add(Row("On", parameterCombo(node.parameter, {ParamType::Trigger, ParamType::Bool}, false)));
            body->add(Row("To", number(node.value, 0.01F, 0.0F, 3600.0F, " s", [](Node& n, const float v) { n.value = v; })));
            break;
        case Kind::Select: {
            const float last = static_cast<float>(std::max<std::size_t>(1U, node.inputs.size()) - 1U);
            auto option = prism::make<prism::NumberField>(std::round(node.value), 1.0F, 0);
            option->setRange(0.0F, last);
            option->onChange = [this, id](const float v) { LiveNode(id, [v](Node& n) { n.value = std::round(v); }); };
            option->onCommit = [this](float) { CommitLive(); };
            body->add(Row("Option", option));
            body->add(Row("By", parameterCombo(node.parameter, {ParamType::Float}, false)));
            body->add(Row("Fade", pair(number(node.fadeSeconds, 0.01F, 0.0F, 5.0F, " s", [](Node& n, const float v) { n.fadeSeconds = v; }),
                                          check("Restart", node.restart, [](Node& n, const bool v) { n.restart = v; }))));
            auto more = prism::make<prism::Button>("Option", prism::Icon::Plus, prism::ButtonStyle::Flat);
            more->setTooltip("Add an input");
            more->onClick = [this, id] { Edit([id](Graph& g) { static_cast<void>(AddAnimationGraphInputSlot(g.nodes, id)); }); };
            auto less = prism::make<prism::Button>("Option", prism::Icon::Minus, prism::ButtonStyle::Flat);
            less->setTooltip("Remove the last input");
            const std::size_t slots = node.inputs.size();
            less->setEnabled(slots > 2U);
            less->onClick = [this, id, slots] {
                if (slots > 0U) {
                    Edit([id, slots](Graph& g) { static_cast<void>(RemoveAnimationGraphInputSlot(g.nodes, id, slots - 1U)); });
                }
            };
            auto buttons = prism::hbox(4.0F);
            buttons->add(more, prism::Slot{1.0F});
            buttons->add(less, prism::Slot{1.0F});
            body->add(Row("", buttons));
            break;
        }
        case Kind::StateMachine: {
            std::vector<std::string> states;
            for (std::size_t slot = 0U; slot < node.inputs.size(); ++slot) {
                states.push_back(graph != nullptr ? AnimationStateName(graph->nodes, node, slot) : AnimationGraphSlotLabel(node.kind, slot));
            }
            if (states.empty()) {
                states.push_back("(no states)");
            }
            auto entry = prism::make<prism::ComboBox>(states, static_cast<int>(std::min<std::size_t>(node.entryState, states.size() - 1U)));
            entry->onChange = [this, id](const int i) { EditNode(id, [i](Node& n) { n.entryState = static_cast<std::uint32_t>(std::max(0, i)); }); };
            body->add(Row("Entry", entry));
            auto addState = prism::make<prism::Button>("Add State", prism::Icon::Plus, prism::ButtonStyle::Default);
            addState->setTooltip("A new state that plays a Clip, placed in the free spot after the others");
            addState->onClick = [this, id] {
                Edit([id](Graph& g) {
                    const auto machine = std::ranges::find(g.nodes, id, &Node::id);
                    static_cast<void>(AddAnimationState(g.nodes, id, Math::Vector2{machine != g.nodes.end() ? static_cast<float>(machine->inputs.size()) * 220.0F : 0.0F, 0.0F}));
                });
            };
            body->add(Row("", pair(open("Open States"), addState)));
            break;
        }
        case Kind::SavePose: {
            auto name = prism::make<prism::TextInput>(node.poseName, "Pose name");
            name->setTooltip("Use Pose nodes find this pose by this name; no two Save Pose nodes may share one");
            name->onCommit = [this, id](const std::string& to) {
                const Scene::AnimationGraphComponent* const graph = GraphPtr();
                const bool taken = graph != nullptr && std::ranges::any_of(graph->nodes, [&](const Node& other) {
                    return other.id != id && other.kind == Kind::SavePose && other.poseName == to;
                });
                if (!to.empty() && !taken) {
                    EditNode(id, [&to](Node& n) { n.poseName = to; });
                }
            };
            body->add(Row("Name", name));
            break;
        }
        case Kind::UsePose: {
            std::vector<std::string> names;
            if (const Scene::AnimationGraphComponent* const graph = GraphPtr(); graph != nullptr) {
                for (const Node& other : graph->nodes) {
                    if (other.kind == Kind::SavePose) {
                        names.push_back(other.poseName);
                    }
                }
            }
            int picked = -1;
            for (std::size_t i = 0U; i < names.size(); ++i) {
                if (names[i] == node.poseName) {
                    picked = static_cast<int>(i);
                }
            }
            if (picked < 0) {
                names.push_back(node.poseName + " (missing)");
                picked = static_cast<int>(names.size()) - 1;
            }
            auto pose = prism::make<prism::ComboBox>(names, picked);
            const std::vector<std::string> listed = names;
            pose->onChange = [this, id, listed](const int i) {
                if (i >= 0 && static_cast<std::size_t>(i) < listed.size() && listed[static_cast<std::size_t>(i)].find(" (missing)") == std::string::npos) {
                    const std::string chosen = listed[static_cast<std::size_t>(i)];
                    EditNode(id, [chosen](Node& n) { n.poseName = chosen; });
                }
            };
            body->add(Row("Pose", pose));
            break;
        }
        case Kind::BlendByBool: {
            body->add(Row("By", parameterCombo(node.parameter, {ParamType::Bool, ParamType::Trigger}, false)));
            body->add(Row("Fade", pair(number(node.fadeSeconds, 0.01F, 0.0F, 5.0F, " s", [](Node& n, const float v) { n.fadeSeconds = v; }),
                                          number(node.fadeBackSeconds, 0.01F, 0.0F, 5.0F, " s back",
                                                 [](Node& n, const float v) { n.fadeBackSeconds = v; }))));
            break;
        }
        case Kind::TwoBoneIK:
        case Kind::ModifyBone:
        case Kind::LookAt: {
            // The skeleton's bones, for the pickers.
            std::vector<std::string> boneNames;
            const Scene::IEntityManager& em = m_editor.m_services->GetEntityManager();
            if (m_view.skeleton != Scene::kInvalidEntity && em.HasComponent<Scene::Skeleton3DComponent>(m_view.skeleton)) {
                for (const Scene::SkeletonBone& bone : em.GetComponent<Scene::Skeleton3DComponent>(m_view.skeleton).bones) {
                    boneNames.push_back(bone.name);
                }
            }
            const auto bonePicker = [this, id, boneNames](const std::string& current, const std::function<void(Node&, const std::string&)>& set) {
                std::vector<std::string> items{"(none)"};
                int selected = 0;
                for (const std::string& name : boneNames) {
                    items.push_back(name);
                    if (name == current) {
                        selected = static_cast<int>(items.size()) - 1;
                    }
                }
                if (!current.empty() && selected == 0) {
                    items.push_back(current);
                    selected = static_cast<int>(items.size()) - 1;
                }
                auto combo = prism::make<prism::ComboBox>(items, selected);
                combo->onChange = [this, id, items, set](const int i) {
                    std::string picked = i <= 0 ? std::string{} : items[static_cast<std::size_t>(i)];
                    EditNode(id, [&set, &picked](Node& n) { set(n, picked); });
                };
                return combo;
            };
            const auto boneSlot = [](const std::size_t slot) {
                return [slot](Node& n, const std::string& name) {
                    if (n.bones.size() <= slot) {
                        n.bones.resize(slot + 1U);
                    }
                    n.bones[slot] = name;
                };
            };
            const auto boneAt = [&node](const std::size_t slot) { return slot < node.bones.size() ? node.bones[slot] : std::string{}; };
            // Three numbers on one row: X, Y, Z.
            const auto triple = [this, id](const Math::Vector3 value, const float step, const std::function<Math::Vector3&(Node&)>& field) {
                auto row = prism::hbox(2.0F);
                static constexpr const char* kAxes[] = {"X", "Y", "Z"};
                const prism::Color colors[] = {prism::theme().axisX, prism::theme().axisY, prism::theme().axisZ};
                const float values[] = {value.x, value.y, value.z};
                for (int axis = 0; axis < 3; ++axis) {
                    auto number = prism::make<prism::NumberField>(values[axis], step, 2);
                    number->setAxisLabel(kAxes[axis], colors[axis]);
                    number->onChange = [this, id, field, axis](const float v) {
                        LiveNode(id, [&field, axis, v](Node& n) {
                            Math::Vector3& f = field(n);
                            (axis == 0 ? f.x : axis == 1 ? f.y : f.z) = v;
                        });
                    };
                    number->onCommit = [this](float) { CommitLive(); };
                    row->add(number, prism::Slot{1.0F});
                }
                return row;
            };
            // Where the effector or the target comes from, and its value.
            const auto targetRows = [&] {
                auto source = prism::make<prism::ComboBox>(std::vector<std::string>{"Fixed point", "Vector3 parameter", "Bone"},
                                                           static_cast<int>(node.targetSource));
                source->onChange = [this, id](const int i) {
                    EditNode(id, [i](Node& n) { n.targetSource = static_cast<Scene::AnimationGraphTargetSource>(std::clamp(i, 0, 2)); });
                };
                body->add(Row("Target", source));
                switch (node.targetSource) {
                    case Scene::AnimationGraphTargetSource::Parameter:
                        body->add(Row("Param", parameterCombo(node.parameter, {ParamType::Vector3}, false)));
                        break;
                    case Scene::AnimationGraphTargetSource::Bone:
                        body->add(Row("Bone", bonePicker(node.targetBone, [](Node& n, const std::string& name) { n.targetBone = name; })));
                        break;
                    case Scene::AnimationGraphTargetSource::Fixed:
                        body->add(Row("At", triple(node.target, 0.01F, [](Node& n) -> Math::Vector3& { return n.target; })));
                        break;
                }
            };
            // How much it applies: its own value, or a Float parameter's.
            const auto alphaRow = [&] {
                std::vector<std::string> names = ParameterNames({ParamType::Float});
                std::vector<std::string> items{"Fixed"};
                int selected = 0;
                for (std::size_t i = 0U; i < names.size(); ++i) {
                    items.push_back(names[i]);
                    if (names[i] == node.alphaParameter) {
                        selected = static_cast<int>(i) + 1;
                    }
                }
                auto by = prism::make<prism::ComboBox>(items, selected);
                by->setTooltip("The Float parameter that sets the alpha (Fixed: the slider)");
                by->onChange = [this, id, names](const int i) {
                    const std::string picked = i <= 0 ? std::string{} : names[static_cast<std::size_t>(i - 1)];
                    EditNode(id, [&picked](Node& n) { n.alphaParameter = picked; });
                };
                auto byBox = prism::make<prism::SizeBox>();
                byBox->setWidthOverride(72.0F);
                byBox->setContent(by);
                body->add(Row("Alpha", pair(valueSlider(0.0F, 1.0F, node.value, node.alphaParameter, false), byBox)));
            };
            if (node.kind == Kind::TwoBoneIK) {
                body->add(Row("Root", bonePicker(boneAt(0U), boneSlot(0U))));
                body->add(Row("Middle", bonePicker(boneAt(1U), boneSlot(1U))));
                body->add(Row("Tip", bonePicker(boneAt(2U), boneSlot(2U))));
                targetRows();
                body->add(Row("Bend to", triple(node.pole, 0.1F, [](Node& n) -> Math::Vector3& { return n.pole; })));
                alphaRow();
            } else if (node.kind == Kind::LookAt) {
                body->add(Row("Bone", bonePicker(boneAt(0U), boneSlot(0U))));
                targetRows();
                body->add(Row("Axis", triple(node.pole, 0.1F, [](Node& n) -> Math::Vector3& { return n.pole; })));
                body->add(Row("Clamp", number(node.clampDegrees, 1.0F, 0.0F, 180.0F, " deg", [](Node& n, const float v) { n.clampDegrees = v; })));
                alphaRow();
            } else {
                body->add(Row("Bone", bonePicker(boneAt(0U), boneSlot(0U))));
                auto mode = prism::make<prism::ComboBox>(std::vector<std::string>{"Add to pose", "Replace pose"}, static_cast<int>(node.modifyMode));
                mode->onChange = [this, id](const int i) {
                    EditNode(id, [i](Node& n) { n.modifyMode = static_cast<Scene::AnimationBoneModifyMode>(std::clamp(i, 0, 1)); });
                };
                auto space = prism::make<prism::ComboBox>(std::vector<std::string>{"Local", "Skeleton"}, static_cast<int>(node.space));
                space->onChange = [this, id](const int i) {
                    EditNode(id, [i](Node& n) { n.space = static_cast<Scene::AnimationBoneSpace>(std::clamp(i, 0, 1)); });
                };
                auto modeRow = prism::hbox(4.0F);
                modeRow->add(mode, prism::Slot{1.0F});
                modeRow->add(space, prism::Slot{1.0F});
                body->add(Row("Mode", modeRow));
                body->add(Row("Move", triple(node.target, 0.01F, [](Node& n) -> Math::Vector3& { return n.target; })));
                body->add(Row("Turn", triple(node.rotationDegrees, 1.0F, [](Node& n) -> Math::Vector3& { return n.rotationDegrees; })));
                body->add(Row("Scale", triple(node.boneScale, 0.01F, [](Node& n) -> Math::Vector3& { return n.boneScale; })));
                alphaRow();
            }
            break;
        }
        case Kind::Slot: {
            auto name = prism::make<prism::TextInput>(node.parameter, "DefaultSlot");
            name->setTooltip("The motion montage slot laid over the input here (a MontageSequencer plays into it)");
            name->onCommit = [this, id](const std::string& to) { EditNode(id, [&to](Node& n) { n.parameter = to; }); };
            body->add(Row("Slot", name));
            // What the montages on this slot are, from the MontageSequencer(s) the graph takes.
            const std::vector<std::string> montages = MontagesOnSlot(node.parameter.empty() ? std::string{"DefaultSlot"} : node.parameter);
            std::string list;
            for (const std::string& montage : montages) {
                list += (list.empty() ? "" : ", ") + montage;
            }
            auto plays = prism::make<prism::Label>(list, prism::FontRole::Small);
            plays->setTooltip("Motion Montages that play over the input here");
            body->add(Row("Plays", plays));
            break;
        }
    }
    return body;
}

} // namespace AE::Editor
