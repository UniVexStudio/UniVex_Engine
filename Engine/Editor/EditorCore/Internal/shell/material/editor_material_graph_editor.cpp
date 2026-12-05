// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_material_graph_editor.h"

#include "editor_asset_notice.h"

#include "editor.h"
#include "editor_chrome.h"
#include "editor_asset_thumbnail.h"
#include "editor_host.h"
#include "editor_layout_store.h"
#include "editor_preview_background.h"
#include "editor_settings.h"
#include "editor_ui_assets.h"
#include "editor_ui_scale.h"
#include "material_asset.h"
#include "material_thumbnail_renderer.h"
#include "material_graph_asset.h"
#include "material_graph_editing.h"

#include "prism/Application.h"
#include "prism/BlueprintGraph.h"
#include "prism/CodeEditor.h"
#include "prism/Containers.h"
#include "prism/Controls.h"
#include "prism/Layouts.h"
#include "prism/Menu.h"
#include "prism/Tabs.h"
#include "prism/TextInput.h"
#include "prism/Theme.h"
#include "prism/Views.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <optional>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace AE::Editor {
namespace {

using Kind = Asset::MaterialGraphNodeKind;
using PinType = Asset::MaterialPinType;

constexpr int kWindowWidth = 1280;
constexpr int kWindowHeight = 800;

[[nodiscard]] prism::Slot CentreSlot() {
    return prism::Slot{0.0F, {}, prism::HAlign::Left, prism::VAlign::Center};
}

[[nodiscard]] std::string NumberText(const float value) {
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%g", static_cast<double>(value));
    return buffer;
}

/// A numeric input takes anything numeric (the compiler widens or narrows what is wired), so the view's
/// own type check, which refuses a float into a vector, must not apply: inputs are Wildcard. Outputs keep
/// their type for the wire's colour.
[[nodiscard]] prism::BlueprintPinType OutputPinType(const PinType type, const bool colour) {
    switch (type) {
        case PinType::Float: return prism::BlueprintPinType::Float;
        case PinType::Vec2:
        case PinType::Vec3:
        case PinType::Vec4: return colour ? prism::BlueprintPinType::Color : prism::BlueprintPinType::Vector;
        case PinType::Texture2D: return prism::BlueprintPinType::Object;
        case PinType::Auto: break;
    }
    return prism::BlueprintPinType::Wildcard;
}

[[nodiscard]] prism::BlueprintNodeCategory CategoryOf(const std::string& category) {
    if (category == "Output") return prism::BlueprintNodeCategory::Event;
    if (category == "Constants") return prism::BlueprintNodeCategory::Variable;
    if (category == "Inputs") return prism::BlueprintNodeCategory::Material;
    if (category == "Texture") return prism::BlueprintNodeCategory::Texture;
    return prism::BlueprintNodeCategory::PureMath;
}

[[nodiscard]] float BodyHeightOf(const Kind kind) {
    switch (kind) {
        case Kind::ConstantFloat:
        case Kind::ConstantVec3:
        case Kind::Color:
        case Kind::TextureSample:
            return std::max(30.0F, prism::theme().controlH);
        default: break;
    }
    return 0.0F;
}

[[nodiscard]] std::string BodySummaryOf(const Asset::MaterialGraphNode& n) {
    switch (n.kind) {
        case Kind::ConstantFloat: return NumberText(n.value[0]);
        case Kind::ConstantVec3: return NumberText(n.value[0]) + ", " + NumberText(n.value[1]) + ", " + NumberText(n.value[2]);
        case Kind::Color: {
            char buffer[16];
            std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X", static_cast<unsigned>(std::clamp(n.value[0], 0.0F, 1.0F) * 255.0F + 0.5F),
                          static_cast<unsigned>(std::clamp(n.value[1], 0.0F, 1.0F) * 255.0F + 0.5F),
                          static_cast<unsigned>(std::clamp(n.value[2], 0.0F, 1.0F) * 255.0F + 0.5F));
            return buffer;
        }
        case Kind::TextureSample: return n.textureSlotName.empty() ? "Albedo" : n.textureSlotName;
        default: break;
    }
    return {};
}

[[nodiscard]] prism::BlueprintNode MakeViewNode(const Asset::MaterialGraphNode& n) {
    const Asset::MaterialGraphNodeInfo& info = Asset::MaterialGraphNodeInfoOf(n.kind);
    prism::BlueprintNode b;
    b.id = static_cast<int>(n.id);
    b.title = n.label.empty() ? info.title : n.label;
    b.subtitle = n.label.empty() ? std::string() : std::string(info.title);
    b.category = CategoryOf(info.category);
    b.style = prism::BlueprintNodeStyle::Header;
    b.pos = prism::Vec2{n.posX, n.posY};
    b.typeKey = std::to_string(static_cast<int>(n.kind));
    b.tooltip = info.help;
    for (std::size_t i = 0U; i < info.inputs.size(); ++i) {
        const Asset::MaterialGraphPinInfo& pin = info.inputs[i];
        prism::BlueprintPin p;
        p.name = pin.name;
        p.kind = prism::BlueprintPinKind::Input;
        p.type = pin.type == PinType::Texture2D ? prism::BlueprintPinType::Object : prism::BlueprintPinType::Wildcard;
        if (!pin.defaultsToUv && (pin.type == PinType::Float || pin.type == PinType::Auto)) {
            p.defaultValue = NumberText(i < n.inputDefaults.size() ? n.inputDefaults[i] : pin.defaultValue);
        }
        b.inputs.push_back(std::move(p));
    }
    for (std::size_t i = 0U; i < info.outputs.size(); ++i) {
        const Asset::MaterialGraphPinInfo& pin = info.outputs[i];
        prism::BlueprintPin p;
        p.name = pin.name;
        p.kind = prism::BlueprintPinKind::Output;
        p.type = OutputPinType(pin.type, (n.kind == Kind::Color && i == 0U) || (n.kind == Kind::TextureSample && i == 0U));
        b.outputs.push_back(std::move(p));
    }
    if (n.kind == Kind::Color) {
        b.preview = prism::BlueprintNode::Preview::Color;
        b.previewValue = NumberText(n.value[0]) + "," + NumberText(n.value[1]) + "," + NumberText(n.value[2]);
    } else if (n.kind == Kind::ConstantFloat) {
        b.preview = prism::BlueprintNode::Preview::Scalar;
        b.previewValue = NumberText(n.value[0]);
    }
    b.bodyH = BodyHeightOf(n.kind);
    b.bodyW = b.bodyH > 0.0F ? 170.0F : 0.0F;
    b.bodySummary = BodySummaryOf(n);
    return b;
}

/// The live preview: pixels read back from the GL render, drawn scaled into the area it is given.
class PixelPreview final : public prism::Widget {
public:
    void setPixels(std::vector<std::uint32_t> pixels, const int width, const int height) {
        m_pixels = std::move(pixels);
        m_width = width;
        m_height = height;
        invalidate();
    }
    prism::Vec2 measure(prism::Vec2 available) override { return m_desired = constrain({std::min(available.x, 200.0F), 200.0F}); }
    /// What the picture is shown in front of (the render is see-through where nothing is drawn).
    void setBackdrop(const prism::Color colour) {
        if (m_backdrop.rgb() != colour.rgb() || m_backdrop.a != colour.a) {
            m_backdrop = colour;
            invalidate();
        }
    }
    void paint(prism::Canvas& c) override {
        c.fillRect(rect(), m_backdrop);
        if (m_width > 0 && m_height > 0 && m_pixels.size() == static_cast<std::size_t>(m_width) * static_cast<std::size_t>(m_height)) {
            c.blitBlend(m_pixels.data(), m_width, m_height, m_width, rect());
        }
    }

    /// Drag (a mouse, or one finger on a touch screen) turns the view; the wheel zooms.
    std::function<void(float, float)> onOrbit;
    std::function<void(float)> onZoom;

    bool onMouseDown(const prism::MouseEvent& e) override {
        if (e.button != prism::MouseButton::Left && e.button != prism::MouseButton::Right) {
            return false;
        }
        m_drag = true;
        m_last = e.pos;
        return true;
    }
    bool onMouseMove(const prism::MouseEvent& e) override {
        if (!m_drag) {
            return false;
        }
        if (onOrbit) {
            onOrbit(e.pos.x - m_last.x, e.pos.y - m_last.y);
        }
        m_last = e.pos;
        return true;
    }
    bool onMouseUp(const prism::MouseEvent&) override {
        const bool was = m_drag;
        m_drag = false;
        return was;
    }
    bool onMouseWheel(const prism::MouseEvent& e) override {
        if (onZoom && e.wheel.y != 0.0F) {
            onZoom(e.wheel.y > 0.0F ? 0.9F : 1.0F / 0.9F);
        }
        return true;
    }
    prism::Cursor cursor() const override { return prism::Cursor::SizeAll; }

private:
    prism::Color m_backdrop = prism::theme().window;
    bool m_drag = false;
    prism::Vec2 m_last;
    std::vector<std::uint32_t> m_pixels;
    int m_width = 0;
    int m_height = 0;
};

[[nodiscard]] prism::Color ToUiColor(const std::array<float, 4>& v) {
    const auto channel = [](const float x) { return static_cast<std::uint8_t>(std::clamp(x, 0.0F, 1.0F) * 255.0F + 0.5F); };
    prism::Color colour;   // the material's own value, not a theme colour
    colour.r = channel(v[0]);
    colour.g = channel(v[1]);
    colour.b = channel(v[2]);
    return colour;
}

} // namespace

// ----------------------------------------------------------------------------------------- the editor

struct EditorMaterialGraphEditor::Impl final {
    Impl(Editor& e, EditorHost& h, EditorMaterialGraphEditor& o) : editor(e), host(h), owner(o) {}

    Editor& editor;
    EditorHost& host;
    EditorMaterialGraphEditor& owner;

    // ---- the document
    std::filesystem::path path;
    Asset::MaterialGraphAsset graph;
    Asset::MaterialGraphAsset saved;
    std::vector<Asset::MaterialGraphAsset> undo;
    std::vector<Asset::MaterialGraphAsset> redo;
    std::string status;
    Asset::MaterialGraphCompileResult compiled;
    std::vector<std::uint32_t> selected;
    struct Clipboard final {
        std::vector<Asset::MaterialGraphNode> nodes;
        std::vector<Asset::MaterialGraphLink> links;
    } clipboard;

    bool compileDirty = true;
    bool canvasDirty = true;
    bool detailsDirty = true;
    bool rebuilding = false;
    bool firstFrame = true;
    bool closeAsked = false;
    bool closeNow = false;

    // ---- the window
    prism::Ref<prism::BlueprintGraph> canvas;
    prism::Ref<prism::ScrollBox> details;
    prism::Ref<prism::ScrollBox> issues;
    prism::Ref<prism::CodeEditor> code;
    prism::Ref<prism::Label> statusLabel;
    prism::Ref<prism::Label> compileLabel;
    prism::Ref<DocumentTab> tab;
    prism::Ref<prism::TabView> tabs;
    prism::Ref<PixelPreview> previewView;
    prism::Ref<prism::ComboBox> previewBackdropCombo;
    /// The live preview: a sphere drawn with the graph's own surface, re-drawn when the code or the size changes.
    std::size_t previewCodeHash = 0U;
    int previewWidth = 0;
    int previewHeight = 0;
    bool previewOk = false;
    std::chrono::steady_clock::time_point previewClock = std::chrono::steady_clock::now();
    float previewTimeDrawn = -1.0F;
    MaterialPreviewShape previewShape = MaterialPreviewShape::Sphere;
    bool previewShapeChanged = false;
    float previewYaw = 0.6245F;
    float previewPitch = 0.35F;
    float previewZoom = 1.0F;

    /// Whether the graph reads the clock, so the preview must keep drawing.
    [[nodiscard]] bool UsesTime() const {
        for (const Asset::MaterialGraphNode& node : graph.nodes) {
            if (node.kind == Asset::MaterialGraphNodeKind::Time) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool Dirty() const { return !(graph == saved); }

    // ---- editing
    bool Edit(const std::function<void(Asset::MaterialGraphAsset&)>& change, const bool fromCanvas = false) {
        Asset::MaterialGraphAsset next = graph;
        change(next);
        if (next == graph) {
            return false;
        }
        std::string why;
        if (!Asset::IsMaterialGraphValid(next, &why)) {
            status = "That would make the graph invalid: " + why;
            canvasDirty = true;   // the view may hold what the asset refused
            return false;
        }
        undo.push_back(graph);
        if (undo.size() > 200U) {
            undo.erase(undo.begin());
        }
        redo.clear();
        graph = std::move(next);
        compileDirty = true;
        detailsDirty = true;
        canvasDirty = canvasDirty || !fromCanvas;
        return true;
    }
    void EditNode(const std::uint32_t id, const std::function<void(Asset::MaterialGraphNode&)>& change) {
        Edit([id, &change](Asset::MaterialGraphAsset& g) {
            if (Asset::MaterialGraphNode* const node = Asset::FindMaterialGraphNode(g, id)) {
                change(*node);
            }
        });
    }
    bool Undo() {
        if (undo.empty()) {
            return false;
        }
        redo.push_back(graph);
        graph = std::move(undo.back());
        undo.pop_back();
        compileDirty = canvasDirty = detailsDirty = true;
        return true;
    }
    bool Redo() {
        if (redo.empty()) {
            return false;
        }
        undo.push_back(graph);
        graph = std::move(redo.back());
        redo.pop_back();
        compileDirty = canvasDirty = detailsDirty = true;
        return true;
    }
    bool Save() {
        if (!Asset::SaveMaterialGraphAsset(graph, path)) {
            status = "Could not save " + path.filename().string() + ".";
            return false;
        }
        saved = graph;
        status = "Saved " + path.filename().string() + ".";
        editor.m_projectFileSnapshotInitialized = false;
        editor.RefreshProjectFileIndex();
        // The material that uses this graph is not the file that changed, and the graph is not an
        // asset the manager loads, so nothing else would tell the renderer: without this the
        // viewport keeps the surface the graph had when the material was last assigned.
        NotifyAssetChangedOnDisk(*editor.m_services, path);
        // The material's own preview caches by material path, which the graph edit did not touch,
        // so it would keep the old surface too. Drop them; the next frame re-renders them.
        editor.RetireAllMaterialThumbnails();
        return true;
    }
    void RequestClose() {
        if (!Dirty()) {
            closeNow = true;
            return;
        }
        if (closeAsked) {
            return;
        }
        closeAsked = true;
        host.App().runInWindow(owner.m_window, [this] {
            auto text = prism::make<prism::Label>("Save the changes to " + path.filename().string() + "?");
            prism::showDialog("Material Graph", text,
                              {prism::DialogButton{"Cancel", false, [this] { closeAsked = false; }},
                               prism::DialogButton{"Don't Save", false, [this] { closeNow = true; }},
                               prism::DialogButton{"Save", true, [this] {
                                   if (Save()) {
                                       closeNow = true;
                                   } else {
                                       closeAsked = false;
                                   }
                               }}},
                              380.0F);
        });
    }

    // ---- the canvas
    [[nodiscard]] std::vector<prism::BlueprintNodeSpec> NodeLibrary() {
        std::vector<prism::BlueprintNodeSpec> library;
        for (const Kind kind : Asset::MaterialGraphNodeKinds()) {
            if (kind == Kind::PbrOutput) {
                continue;
            }
            const Asset::MaterialGraphNodeInfo& info = Asset::MaterialGraphNodeInfoOf(kind);
            prism::BlueprintNodeSpec spec;
            spec.category = info.category;
            spec.name = info.title;
            spec.keywords = info.help;
            spec.make = [kind] {
                Asset::MaterialGraphNode node;
                node.id = 1U;
                node.kind = kind;
                return MakeViewNode(node);
            };
            library.push_back(std::move(spec));
        }
        return library;
    }

    int Spawn(const prism::BlueprintNodeSpec& spec, const prism::Vec2 world) {
        std::optional<Kind> kind;
        for (const Kind candidate : Asset::MaterialGraphNodeKinds()) {
            if (candidate != Kind::PbrOutput && spec.name == Asset::MaterialGraphNodeInfoOf(candidate).title) {
                kind = candidate;
            }
        }
        if (!kind.has_value() || !canvas) {
            return -1;
        }
        std::uint32_t added = 0U;
        if (!Edit([&](Asset::MaterialGraphAsset& g) { added = Asset::AddMaterialGraphNode(g, *kind, world.x, world.y); }, true) || added == 0U) {
            return -1;
        }
        const Asset::MaterialGraphNode* const node = Asset::FindMaterialGraphNode(graph, added);
        if (node == nullptr) {
            return -1;
        }
        rebuilding = true;
        canvas->addNode(MakeViewNode(*node));
        if (node->kind == Kind::ConstantFloat || node->kind == Kind::ConstantVec3 || node->kind == Kind::Color || node->kind == Kind::TextureSample) {
            canvas->setNodeBody(static_cast<int>(added), BuildBody(*node));
        }
        rebuilding = false;
        selected = {added};
        return static_cast<int>(added);
    }

    prism::Ref<prism::Widget> BuildBody(const Asset::MaterialGraphNode& n) {
        const std::uint32_t id = n.id;
        const auto number = [this, id](const float value, const std::size_t component) {
            auto field = prism::make<prism::NumberField>(value, 0.05F, 3);
            field->onCommit = [this, id, component](const float v) {
                EditNode(id, [v, component](Asset::MaterialGraphNode& node) { node.value[component] = std::isfinite(v) ? v : 0.0F; });
            };
            return field;
        };
        switch (n.kind) {
            case Kind::ConstantFloat:
                return number(n.value[0], 0U);
            case Kind::ConstantVec3: {
                auto row = prism::hbox(2.0F);
                for (std::size_t c = 0U; c < 3U; ++c) {
                    row->add(number(n.value[c], c), prism::Slot{1.0F});
                }
                return row;
            }
            case Kind::Color: {
                auto field = prism::make<prism::ColorField>(ToUiColor(n.value));
                std::weak_ptr<prism::ColorField> weak = field;
                field->onCommit = [this, id, weak] {
                    if (const auto f = weak.lock()) {
                        const prism::Color c = f->color();
                        EditNode(id, [c](Asset::MaterialGraphNode& node) {
                            node.value[0] = static_cast<float>(c.r) / 255.0F;
                            node.value[1] = static_cast<float>(c.g) / 255.0F;
                            node.value[2] = static_cast<float>(c.b) / 255.0F;
                        });
                    }
                };
                return field;
            }
            case Kind::TextureSample: {
                auto field = prism::make<prism::TextInput>(n.textureSlotName, "Albedo");
                field->onCommit = [this, id](const std::string& v) {
                    EditNode(id, [&v](Asset::MaterialGraphNode& node) { node.textureSlotName = v; });
                };
                return field;
            }
            default: break;
        }
        return nullptr;
    }

    void RebuildCanvas() {
        if (!canvas) {
            return;
        }
        rebuilding = true;
        canvas->clear();
        for (const Asset::MaterialGraphNode& node : graph.nodes) {
            canvas->addNode(MakeViewNode(node));
        }
        for (const Asset::MaterialGraphLink& link : graph.links) {
            const Asset::MaterialGraphNode* const from = Asset::FindMaterialGraphNode(graph, link.fromNodeId);
            if (from == nullptr) {
                continue;
            }
            const Asset::MaterialGraphNodeInfo& info = Asset::MaterialGraphNodeInfoOf(from->kind);
            const bool colour = (from->kind == Kind::Color || from->kind == Kind::TextureSample) && link.fromOutputIndex == 0U;
            canvas->connectPins(static_cast<int>(link.fromNodeId), static_cast<int>(link.fromOutputIndex), static_cast<int>(link.toNodeId),
                                static_cast<int>(link.toInputIndex), OutputPinType(info.outputs[link.fromOutputIndex].type, colour));
        }
        for (const Asset::MaterialGraphNode& node : graph.nodes) {
            if (BodyHeightOf(node.kind) > 0.0F) {
                canvas->setNodeBody(static_cast<int>(node.id), BuildBody(node));
            }
        }
        std::erase_if(selected, [this](const std::uint32_t id) { return Asset::FindMaterialGraphNode(graph, id) == nullptr; });
        for (const std::uint32_t id : selected) {
            canvas->select(static_cast<int>(id), true);
        }
        canvas->commit("Sync");   // the view's own last state, so the next commit reports only what the user did
        rebuilding = false;
        if (firstFrame) {
            canvas->frameAll();
            firstFrame = false;
        }
        ApplyCompileToCanvas();
        canvasDirty = false;
    }

    /// What the view changed (a node moved, deleted, wired, a value typed in a pin's box) into the asset.
    void ApplyCanvasEdit() {
        if (rebuilding || !canvas) {
            return;
        }
        const prism::BlueprintGraph& view = *canvas;
        Edit([&view](Asset::MaterialGraphAsset& g) {
            std::vector<std::uint32_t> gone;
            for (const Asset::MaterialGraphNode& node : g.nodes) {
                if (node.kind != Kind::PbrOutput && view.findNode(static_cast<int>(node.id)) == nullptr) {
                    gone.push_back(node.id);
                }
            }
            if (!gone.empty()) {
                static_cast<void>(Asset::RemoveMaterialGraphNodes(g, gone));
            }
            for (Asset::MaterialGraphNode& node : g.nodes) {
                const prism::BlueprintNode* const drawn = view.findNode(static_cast<int>(node.id));
                if (drawn == nullptr) {
                    continue;
                }
                node.posX = drawn->pos.x;
                node.posY = drawn->pos.y;
            }
            // The number in an unwired input's box.
            for (const Asset::MaterialGraphNode& node : std::vector<Asset::MaterialGraphNode>(g.nodes)) {
                const prism::BlueprintNode* const drawn = view.findNode(static_cast<int>(node.id));
                if (drawn == nullptr) {
                    continue;
                }
                const Asset::MaterialGraphNodeInfo& info = Asset::MaterialGraphNodeInfoOf(node.kind);
                for (std::size_t i = 0U; i < info.inputs.size() && i < drawn->inputs.size(); ++i) {
                    const Asset::MaterialGraphPinInfo& pin = info.inputs[i];
                    if (pin.defaultsToUv || (pin.type != PinType::Float && pin.type != PinType::Auto) || drawn->inputs[i].defaultValue.empty()) {
                        continue;
                    }
                    char* end = nullptr;
                    const float typed = std::strtof(drawn->inputs[i].defaultValue.c_str(), &end);
                    const float current = i < node.inputDefaults.size() ? node.inputDefaults[i] : pin.defaultValue;
                    if (end != drawn->inputs[i].defaultValue.c_str() && std::isfinite(typed) && std::abs(typed - current) > 1e-7F) {
                        static_cast<void>(Asset::SetMaterialGraphInputDefault(g, node.id, i, typed));
                    }
                }
            }
            // The wires, one to an input (the last wins).
            std::vector<Asset::MaterialGraphLink> links;
            for (const prism::BlueprintWire& wire : view.wires()) {
                const Asset::MaterialGraphLink link{static_cast<std::uint32_t>(wire.fromNodeId), static_cast<std::uint32_t>(wire.fromPinIndex),
                                                    static_cast<std::uint32_t>(wire.toNodeId), static_cast<std::uint32_t>(wire.toPinIndex)};
                std::erase_if(links, [&link](const Asset::MaterialGraphLink& l) { return l.toNodeId == link.toNodeId && l.toInputIndex == link.toInputIndex; });
                links.push_back(link);
            }
            g.links = std::move(links);
        }, true);
    }

    bool NodeAction(const std::string& action, const std::vector<int>& ids) {
        std::vector<std::uint32_t> chosen;
        for (const int id : ids) {
            const Asset::MaterialGraphNode* const node = Asset::FindMaterialGraphNode(graph, static_cast<std::uint32_t>(id));
            if (node != nullptr && node->kind != Kind::PbrOutput) {
                chosen.push_back(node->id);
            }
        }
        const auto copyChosen = [this, &chosen] {
            clipboard.nodes.clear();
            clipboard.links.clear();
            for (const std::uint32_t id : chosen) {
                clipboard.nodes.push_back(*Asset::FindMaterialGraphNode(graph, id));
            }
            for (const Asset::MaterialGraphLink& link : graph.links) {
                const auto in = [&chosen](const std::uint32_t id) { return std::ranges::find(chosen, id) != chosen.end(); };
                if (in(link.fromNodeId) && in(link.toNodeId)) {
                    clipboard.links.push_back(link);
                }
            }
        };
        const auto pasteClipboard = [this] {
            if (clipboard.nodes.empty()) {
                return;
            }
            std::vector<std::uint32_t> made;
            Edit([&](Asset::MaterialGraphAsset& g) {
                std::map<std::uint32_t, std::uint32_t> renamed;
                for (Asset::MaterialGraphNode node : clipboard.nodes) {
                    const std::uint32_t fresh = Asset::NextMaterialGraphNodeId(g);
                    renamed[node.id] = fresh;
                    node.id = fresh;
                    node.posX += 40.0F;
                    node.posY += 40.0F;
                    g.nodes.push_back(std::move(node));
                    made.push_back(fresh);
                }
                for (const Asset::MaterialGraphLink& link : clipboard.links) {
                    g.links.push_back(Asset::MaterialGraphLink{renamed[link.fromNodeId], link.fromOutputIndex, renamed[link.toNodeId], link.toInputIndex});
                }
            });
            for (Asset::MaterialGraphNode& node : clipboard.nodes) {   // the next paste lands further along
                node.posX += 40.0F;
                node.posY += 40.0F;
            }
            selected = made;
        };
        if (action == "Delete") {
            Edit([&chosen](Asset::MaterialGraphAsset& g) { static_cast<void>(Asset::RemoveMaterialGraphNodes(g, chosen)); });
            return true;
        }
        if (action == "Copy") {
            copyChosen();
            return true;
        }
        if (action == "Cut") {
            copyChosen();
            Edit([&chosen](Asset::MaterialGraphAsset& g) { static_cast<void>(Asset::RemoveMaterialGraphNodes(g, chosen)); });
            return true;
        }
        if (action == "Duplicate") {
            copyChosen();
            pasteClipboard();
            return true;
        }
        if (action == "Paste") {
            pasteClipboard();
            return true;
        }
        return false;
    }

    // ---- compile
    void Compile() {
        compiled = Asset::CompileMaterialGraphToGlsl(graph);
        compileDirty = false;
        ApplyCompileToCanvas();
        if (code) {
            if (compiled.ok) {
                code->setText(compiled.glslSource);
            } else {
                std::string text = "// The graph does not compile yet:\n";
                for (const std::string& error : compiled.errors) {
                    text += "//   " + error + "\n";
                }
                code->setText(text);
            }
        }
        if (compileLabel) {
            std::size_t warnings = 0U;
            for (const Asset::MaterialGraphIssue& issue : compiled.issues) {
                warnings += issue.error ? 0U : 1U;
            }
            std::string text = compiled.ok ? "Compiled: " + std::to_string(graph.nodes.size()) + " nodes, " + std::to_string(compiled.glslSource.size()) + " bytes of GLSL"
                                           : "Does not compile: " + (compiled.errors.empty() ? std::string("unknown problem") : compiled.errors.front());
            if (warnings > 0U) {
                text += " (" + std::to_string(warnings) + (warnings == 1U ? " warning)" : " warnings)");
            }
            compileLabel->setText(text);
            compileLabel->setColor(prism::ThemeColor(compiled.ok ? &prism::Theme::textDim : &prism::Theme::error));
        }
        RebuildIssues();
        if (tabs) {
            // The Issues tab carries its count, so a problem is never out of sight.
            // (The tab's title is fixed; the count shows in the footer and on the nodes.)
        }
    }

    void ApplyCompileToCanvas() {
        if (!canvas) {
            return;
        }
        prism::BlueprintCompileReport report;
        for (const Asset::MaterialGraphIssue& issue : compiled.issues) {
            (issue.error ? report.errors : report.warnings) += 1;
            report.messages.push_back(issue.message);
            if (issue.nodeId != 0U && report.nodeIssues.find(static_cast<int>(issue.nodeId)) == report.nodeIssues.end()) {
                report.nodeIssues[static_cast<int>(issue.nodeId)] = issue.message;
            }
        }
        canvas->setCompileResult(std::move(report));
    }

    void RebuildIssues() {
        if (!issues) {
            return;
        }
        auto list = prism::vbox(2.0F);
        list->setPadding(prism::Margin(8.0F));
        if (compiled.issues.empty()) {
            auto none = prism::make<prism::Label>("No problems.");
            none->setColor(prism::ThemeColor(&prism::Theme::textDim));
            list->add(none);
        }
        for (const Asset::MaterialGraphIssue& issue : compiled.issues) {
            const std::uint32_t id = issue.nodeId;
            const Asset::MaterialGraphNode* const node = id != 0U ? Asset::FindMaterialGraphNode(graph, id) : nullptr;
            const std::string where = node != nullptr ? std::string(Asset::MaterialGraphNodeInfoOf(node->kind).title) + " #" + std::to_string(id) + ": " : std::string();
            auto row = prism::make<prism::Button>(where + issue.message);
            row->onClick = [this, id] {
                if (id != 0U && canvas) {
                    canvas->clearSelection();
                    canvas->select(static_cast<int>(id), false);
                    canvas->frameSelection();
                }
            };
            list->add(row);
        }
        issues->setContent(list);
    }

    // ---- the details
    void RebuildDetails() {
        if (!details) {
            return;
        }
        auto grid = prism::make<prism::PropertyGrid>();
        const auto number = [this](const float value, const float step, const int decimals, std::function<void(Asset::MaterialGraphAsset&, float)> set) {
            auto field = prism::make<prism::NumberField>(value, step, decimals);
            field->onCommit = [this, set = std::move(set)](const float v) {
                Edit([&](Asset::MaterialGraphAsset& g) { set(g, v); });
            };
            return field;
        };
        const auto text = [this](const std::string& value, const std::string& hint, std::function<void(Asset::MaterialGraphAsset&, const std::string&)> set) {
            auto field = prism::make<prism::TextInput>(value, hint);
            field->onCommit = [this, set = std::move(set)](const std::string& v) {
                Edit([&](Asset::MaterialGraphAsset& g) { set(g, v); });
            };
            return field;
        };

        const Asset::MaterialGraphNode* const node =
            selected.size() == 1U ? Asset::FindMaterialGraphNode(graph, selected.front()) : nullptr;
        if (node != nullptr) {
            const std::uint32_t id = node->id;
            const Asset::MaterialGraphNodeInfo& info = Asset::MaterialGraphNodeInfoOf(node->kind);
            const int cat = grid->addCategory(info.title);
            auto help = prism::make<prism::Label>(info.help, prism::FontRole::Small);
            help->setColor(prism::ThemeColor(&prism::Theme::textDim));
            grid->addRow(cat, "About", help);
            grid->addRow(cat, "Name", text(node->label, info.title, [id](auto& g, const std::string& v) {
                             if (auto* n = Asset::FindMaterialGraphNode(g, id)) n->label = v;
                         }),
                         "What this node is called on the canvas");
            const auto value = [&](const char* label, const std::size_t component, const char* tip) {
                grid->addRow(cat, label, number(node->value[component], 0.05F, 3, [id, component](auto& g, const float v) {
                                 if (auto* n = Asset::FindMaterialGraphNode(g, id)) n->value[component] = v;
                             }),
                             tip);
            };
            if (node->kind == Kind::ConstantFloat) {
                value("Value", 0U, "The number");
            } else if (node->kind == Kind::ConstantVec3) {
                value("X", 0U, "");
                value("Y", 1U, "");
                value("Z", 2U, "");
            } else if (node->kind == Kind::Color) {
                auto swatch = prism::make<prism::ColorField>(ToUiColor(node->value));
                std::weak_ptr<prism::ColorField> weak = swatch;
                swatch->onCommit = [this, id, weak] {
                    if (const auto f = weak.lock()) {
                        const prism::Color c = f->color();
                        EditNode(id, [c](Asset::MaterialGraphNode& n) {
                            n.value[0] = static_cast<float>(c.r) / 255.0F;
                            n.value[1] = static_cast<float>(c.g) / 255.0F;
                            n.value[2] = static_cast<float>(c.b) / 255.0F;
                        });
                    }
                };
                grid->addRow(cat, "Color", swatch, "Tap to pick the colour");
                value("Red", 0U, "0 to 1");
                value("Green", 1U, "0 to 1");
                value("Blue", 2U, "0 to 1");
                value("Alpha", 3U, "0 to 1");
            }
            if (node->kind == Kind::ConstantFloat || node->kind == Kind::ConstantVec3 || node->kind == Kind::Color) {
                grid->addRow(cat, "Parameter", text(node->parameterName, "(not a parameter)", [id](auto& g, const std::string& v) {
                                 if (auto* n = Asset::FindMaterialGraphNode(g, id)) n->parameterName = v;
                             }),
                             "Name it and a material can change this value by that name");
            }
            if (node->kind == Kind::TextureSample) {
                static const std::vector<std::string> kSlots{"Albedo", "Normal", "Roughness", "Metallic", "Occlusion", "Emissive", "Height", "Mask"};
                auto slots = prism::make<prism::ComboBox>(kSlots, -1);
                for (std::size_t s = 0U; s < kSlots.size(); ++s) {
                    if (kSlots[s] == (node->textureSlotName.empty() ? std::string("Albedo") : node->textureSlotName)) {
                        slots->setSelected(static_cast<int>(s));
                    }
                }
                slots->onChange = [this, id](const int v) {
                    if (v >= 0 && static_cast<std::size_t>(v) < kSlots.size()) {
                        EditNode(id, [v](Asset::MaterialGraphNode& n) { n.textureSlotName = kSlots[static_cast<std::size_t>(v)]; });
                    }
                };
                grid->addRow(cat, "Slot", slots, "Which map of the material this reads");
                grid->addRow(cat, "Slot Name", text(node->textureSlotName, "Albedo", [id](auto& g, const std::string& v) {
                                 if (auto* n = Asset::FindMaterialGraphNode(g, id)) n->textureSlotName = v;
                             }),
                             "Any name: the material binds a texture to it");
            }
            // Every input that nothing is wired to, as a number (a vector input reads it in each of its parts).
            bool anyInput = false;
            for (std::size_t i = 0U; i < info.inputs.size(); ++i) {
                const Asset::MaterialGraphPinInfo& pin = info.inputs[i];
                const bool wired = std::ranges::any_of(graph.links, [&](const Asset::MaterialGraphLink& l) { return l.toNodeId == id && l.toInputIndex == i; });
                if (wired || pin.defaultsToUv) {
                    continue;
                }
                if (!anyInput) {
                    anyInput = true;
                }
                const float current = i < node->inputDefaults.size() ? node->inputDefaults[i] : pin.defaultValue;
                grid->addRow(cat, pin.name, number(current, 0.05F, 3, [id, i](auto& g, const float v) { static_cast<void>(Asset::SetMaterialGraphInputDefault(g, id, i, v)); }),
                             pin.type == PinType::Vec2 || pin.type == PinType::Vec3 || pin.type == PinType::Vec4 ? "Used for each part of the vector, until something is wired in" : "Used until something is wired in");
            }
            // Its problems.
            for (const Asset::MaterialGraphIssue& issue : compiled.issues) {
                if (issue.nodeId == id) {
                    auto note = prism::make<prism::Label>(issue.message, prism::FontRole::Small);
                    note->setColor(prism::ThemeColor(issue.error ? &prism::Theme::error : &prism::Theme::warning));
                    grid->addRow(cat, issue.error ? "Error" : "Warning", note);
                }
            }
            if (node->kind != Kind::PbrOutput) {
                auto remove = prism::make<prism::Button>("Delete Node");
                remove->onClick = [this, id] {
                    Edit([id](Asset::MaterialGraphAsset& g) { static_cast<void>(Asset::RemoveMaterialGraphNodes(g, {id})); });
                };
                grid->addRow(cat, "", remove);
            }
        } else {
            const int cat = grid->addCategory("Graph");
            grid->addRow(cat, "Name", text(graph.name, "Material", [](auto& g, const std::string& v) { if (!v.empty()) g.name = v; }));
            const int shader = grid->addCategory("Shader (GLSL)");
            {
                static const std::vector<std::string> kVersions{"330", "430", "450"};
                int current = 2;
                for (std::size_t v = 0U; v < kVersions.size(); ++v) {
                    current = std::to_string(graph.settings.glslVersion) == kVersions[v] ? static_cast<int>(v) : current;
                }
                auto version = prism::make<prism::ComboBox>(kVersions, current);
                version->onChange = [this](const int v) {
                    if (v >= 0 && v < 3) {
                        Edit([v](Asset::MaterialGraphAsset& g) { g.settings.glslVersion = static_cast<std::uint32_t>(std::stoul(kVersions[static_cast<std::size_t>(v)])); });
                    }
                };
                grid->addRow(shader, "GLSL Version", version, "The #version the generated code declares");
            }
            grid->addRow(shader, "Function", text(graph.settings.entryPoint, "EvaluateMaterialGraph", [](auto& g, const std::string& v) {
                             if (!v.empty()) g.settings.entryPoint = v;
                         }),
                         "The name of the generated surface function");
            auto comments = prism::make<prism::CheckBox>("", graph.settings.comments);
            comments->onChange = [this](const bool v) { Edit([v](Asset::MaterialGraphAsset& g) { g.settings.comments = v; }); };
            grid->addRow(shader, "Node Comments", comments, "Each node's name as a comment in the code");
            const int surface = grid->addCategory("Surface");
            auto blend = prism::make<prism::ComboBox>(std::vector<std::string>{"Opaque", "Masked", "Translucent", "Additive"}, static_cast<int>(graph.settings.blend));
            blend->onChange = [this](const int v) {
                Edit([v](Asset::MaterialGraphAsset& g) { g.settings.blend = static_cast<Asset::MaterialGraphBlend>(std::clamp(v, 0, 3)); });
            };
            grid->addRow(surface, "Blend", blend, "Masked drops pixels below the cutoff; Translucent and Additive blend with what is behind");
            grid->addRow(surface, "Alpha Cutoff", number(graph.settings.alphaCutoff, 0.05F, 2, [](auto& g, const float v) { g.settings.alphaCutoff = std::clamp(v, 0.0F, 1.0F); }),
                         "Masked: pixels whose opacity is below this are dropped");
            auto twoSided = prism::make<prism::CheckBox>("", graph.settings.twoSided);
            twoSided->onChange = [this](const bool v) { Edit([v](Asset::MaterialGraphAsset& g) { g.settings.twoSided = v; }); };
            grid->addRow(surface, "Two Sided", twoSided, "Draw both faces");
            auto unlit = prism::make<prism::CheckBox>("", graph.settings.unlit);
            unlit->onChange = [this](const bool v) { Edit([v](Asset::MaterialGraphAsset& g) { g.settings.unlit = v; }); };
            grid->addRow(surface, "Unlit", unlit, "Colour and emission only, no lighting");
            if (!compiled.parameters.empty() || !compiled.textureSlots.empty()) {
                const int outputs = grid->addCategory("What a material can set");
                for (const Asset::MaterialGraphParameter& p : compiled.parameters) {
                    grid->addRow(outputs, p.name, prism::make<prism::Label>(p.type == PinType::Float ? "number" : "vector", prism::FontRole::Small));
                }
                for (const Asset::MaterialGraphTextureSlot& s : compiled.textureSlots) {
                    grid->addRow(outputs, s.name, prism::make<prism::Label>("texture", prism::FontRole::Small));
                }
            }
        }
        details->setContent(grid);
    }

    // ---- the window
    prism::Ref<prism::Widget> Build() {
        canvas = prism::make<prism::BlueprintGraph>();
        prism::BlueprintGraph::Features features;
        features.toolbar = false;
        features.crumbs = false;
        features.minimap = true;
        features.watermark = false;
        features.shortcuts = false;
        features.history = false;   // the editor's undo: every change is an edit of the asset
        features.comments = false;
        canvas->setFeatures(features);
        canvas->clear();
        canvas->setPreset(prism::BlueprintGraphPreset::MaterialShader);
        canvas->clear();   // the preset's demo nodes are not this graph's
        canvas->setNodeLibrary(NodeLibrary());
        canvas->onSpawn = [this](const prism::BlueprintNodeSpec& spec, const prism::Vec2 world) { return Spawn(spec, world); };
        canvas->onCommit = [this](const std::string&) { ApplyCanvasEdit(); };
        canvas->onSelectionChanged = [this](const std::vector<int>& ids) {
            if (rebuilding) {
                return;
            }
            selected.clear();
            for (const int id : ids) {
                selected.push_back(static_cast<std::uint32_t>(id));
            }
            detailsDirty = true;
        };
        canvas->onNodeAction = [this](const std::string& action, const std::vector<int>& ids) { return NodeAction(action, ids); };
        canvas->nodeLocked = [this](const int id) {
            const Asset::MaterialGraphNode* const node = Asset::FindMaterialGraphNode(graph, static_cast<std::uint32_t>(id));
            return node != nullptr && node->kind == Kind::PbrOutput;
        };
        canvas->canConnectHook = [this](const int fromNode, const int fromPin, const int toNode, const int toPin, std::string* why) {
            return Asset::CanConnectMaterialGraph(graph, static_cast<std::uint32_t>(fromNode), static_cast<std::uint32_t>(fromPin),
                                                  static_cast<std::uint32_t>(toNode), static_cast<std::uint32_t>(toPin), why);
        };
        canvas->onNodeRenamed = [this](const int id, const std::string& to) {
            EditNode(static_cast<std::uint32_t>(id), [&to](Asset::MaterialGraphNode& n) { n.label = to; });
        };

        details = prism::make<prism::ScrollBox>();
        issues = prism::make<prism::ScrollBox>();
        code = prism::make<prism::CodeEditor>("", prism::SyntaxLanguage::Glsl);
        code->setReadOnly(true);

        auto glslPage = prism::vbox(4.0F);
        {
            auto row = prism::hbox(4.0F);
            row->setPadding(prism::Margin(6.0F, 4.0F, 6.0F, 2.0F));
            auto copy = ToolButton(prism::Icon::Copy, "Copy the generated GLSL", "Copy");
            copy->onClick = [this] {
                if (prism::Application::exists()) {
                    prism::Application::get().platform().setClipboard(code->text());
                    status = "Copied the GLSL.";
                }
            };
            auto exportButton = ToolButton(prism::Icon::Save, "Write the generated GLSL beside the graph, as a .glsl file", "Export");
            exportButton->onClick = [this] {
                if (!compiled.ok) {
                    status = "Fix the errors first: the graph does not compile.";
                    return;
                }
                std::filesystem::path out = path;
                out.replace_extension(".glsl");
                std::ofstream file(out, std::ios::binary | std::ios::trunc);
                file << compiled.glslSource;
                status = file ? "Exported " + out.filename().string() + "." : "Could not write " + out.filename().string() + ".";
            };
            row->add(copy, CentreSlot());
            row->add(exportButton, CentreSlot());
            glslPage->add(row);
            glslPage->add(code, prism::Slot{1.0F});
        }

        tabs = prism::make<prism::TabView>();
        tabs->addTab("Details", prism::Icon::Properties, Panel(details));
        tabs->addTab("GLSL", prism::Icon::Script, Panel(glslPage));
        tabs->addTab("Issues", prism::Icon::Warning, Panel(issues));

        previewView = prism::make<PixelPreview>();
        auto previewPane = prism::vbox(0.0F);
        {
            auto shapes = prism::make<prism::Segmented>();
            shapes->add("Sphere", prism::Icon::Sphere, "Preview on a sphere");
            shapes->add("Box", prism::Icon::Cube, "Preview on a box");
            shapes->add("Plane", prism::Icon::Plane, "Preview on a flat plane (UV 0 to 1)");
            // Dev check hook (like the --material-graph flags): AE_MATERIAL_PREVIEW_SHAPE=0|1|2 starts on that shape.
            int startShape = 0;
            if (const char* env = std::getenv("AE_MATERIAL_PREVIEW_SHAPE"); env != nullptr && env[0] >= '0' && env[0] <= '2') {
                startShape = env[0] - '0';
            }
            previewShape = startShape == 1 ? MaterialPreviewShape::Box : startShape == 2 ? MaterialPreviewShape::Plane : MaterialPreviewShape::Sphere;
            previewShapeChanged = startShape != 0;
            shapes->setSelected(startShape);
            shapes->onSelect = [this](const int index) {
                previewShape = index == 1 ? MaterialPreviewShape::Box
                               : index == 2 ? MaterialPreviewShape::Plane
                                            : MaterialPreviewShape::Sphere;
                previewShapeChanged = true;
            };
            previewView->onOrbit = [this](const float dx, const float dy) {
                previewYaw -= dx * 0.01F;
                previewPitch = std::clamp(previewPitch + dy * 0.01F, -1.45F, 1.45F);
                previewShapeChanged = true;
            };
            previewView->onZoom = [this](const float factor) {
                previewZoom = std::clamp(previewZoom * factor, 0.35F, 4.0F);
                previewShapeChanged = true;
            };
            // Buttons do what a wheel and a pinch would, so a touch screen needs neither.
            auto zoomIn = ToolButton(prism::Icon::Plus, "Zoom in", "");
            zoomIn->onClick = [this] { previewZoom = std::clamp(previewZoom * 0.8F, 0.35F, 4.0F); previewShapeChanged = true; };
            auto zoomOut = ToolButton(prism::Icon::Minus, "Zoom out", "");
            zoomOut->onClick = [this] { previewZoom = std::clamp(previewZoom * 1.25F, 0.35F, 4.0F); previewShapeChanged = true; };
            auto reset = ToolButton(prism::Icon::Refresh, "Reset the view", "");
            reset->onClick = [this] { previewYaw = 0.6245F; previewPitch = 0.35F; previewZoom = 1.0F; previewShapeChanged = true; };
            auto shapeRow = prism::hbox(4.0F);
            shapeRow->setPadding(prism::Margin(6.0F, 4.0F, 6.0F, 4.0F));
            shapeRow->add(shapes, CentreSlot());
            shapeRow->add(zoomOut, CentreSlot());
            shapeRow->add(zoomIn, CentreSlot());
            shapeRow->add(reset, CentreSlot());
            // What the picture sits in front of: a setting of the editor (Preferences > Editor/Preview), chosen here too.
            auto backdrop = prism::make<prism::ComboBox>(PreviewBackgroundNames(), static_cast<int>(editor.m_extendedPreferences.previewBackgroundMode));
            backdrop->setTooltip("Preview background");
            backdrop->onChange = [this](const int mode) {
                static_cast<void>(editor.SetEditorSetting(EditorSettingId::kPreviewBackgroundMode, static_cast<std::int64_t>(mode)));
            };
            previewBackdropCombo = backdrop;
            previewPane->add(shapeRow);
            auto backdropRow = prism::hbox(6.0F);
            backdropRow->setPadding(prism::Margin(6.0F, 0.0F, 6.0F, 4.0F));
            backdropRow->add(prism::make<prism::Label>("Background", prism::FontRole::Small), CentreSlot());
            backdropRow->add(backdrop, prism::Slot{1.0F, {}, prism::HAlign::Fill, prism::VAlign::Center});
            previewPane->add(backdropRow);
            previewPane->add(previewView, prism::Slot{1.0F});
        }
        auto side = prism::make<prism::Splitter>(prism::Orientation::Vertical);
        side->add(previewPane, prism::Splitter::Pane{330.0F, 170.0F, 700.0F, false});
        side->add(tabs, prism::Splitter::Pane{400.0F, 160.0F, 1e9F, true});
        EditorLayoutStore::Instance().BindSplitter("materialgraph.side", *side);

        auto columns = prism::make<prism::Splitter>(prism::Orientation::Horizontal);
        columns->add(canvas, prism::Splitter::Pane{900.0F, 400.0F, 1e9F, true});
        columns->add(side, prism::Splitter::Pane{380.0F, 260.0F, 900.0F, false});
        EditorLayoutStore::Instance().BindSplitter("materialgraph.columns", *columns);

        statusLabel = prism::make<prism::Label>("", prism::FontRole::Small);
        statusLabel->setColor(prism::ThemeColor(&prism::Theme::textDim));
        compileLabel = prism::make<prism::Label>("", prism::FontRole::Small);
        auto footerRow = prism::hbox(8.0F);
        footerRow->add(compileLabel, prism::Slot{1.0F, {}, prism::HAlign::Left, prism::VAlign::Center});
        footerRow->add(statusLabel, prism::Slot{0.0F, {}, prism::HAlign::Right, prism::VAlign::Center});

        auto window = prism::vbox();
        window->add(BuildTitleBar());
        window->add(columns, prism::Slot{1.0F});
        window->add(WindowFooter(footerRow));

        auto frame = prism::make<prism::Border>();
        frame->setBackground(prism::ThemeColor(&prism::Theme::window));
        frame->setBorder(prism::ThemeColor(&prism::Theme::border), prism::Margin(1.0F));
        frame->setChild(window);
        return frame;
    }

    prism::Ref<prism::Widget> BuildTitleBar() {
        tab = prism::make<DocumentTab>();
        tab->setFallbackIcon(prism::Icon::Material);
        tab->setName(path.stem().string());

        EditorHeaderDesc desc;
        desc.documentTab = tab;
        desc.toolbarRow = BuildToolbar();
        desc.onClose = [this] { RequestClose(); };
        desc.menus.push_back({"File", [this] {
            std::vector<prism::MenuItem> items;
            items.push_back(prism::MenuItem::Item("Save", [this] { static_cast<void>(Save()); }, "", prism::Icon::Save));
            items.push_back(prism::MenuItem::Sep());
            items.push_back(prism::MenuItem::Item("Close", [this] { RequestClose(); }, "", prism::Icon::Close));
            return items;
        }});
        desc.menus.push_back({"Edit", [this] {
            prism::MenuItem undoItem = prism::MenuItem::Item("Undo", [this] { static_cast<void>(Undo()); }, "", prism::Icon::Undo);
            undoItem.enabled = !undo.empty();
            prism::MenuItem redoItem = prism::MenuItem::Item("Redo", [this] { static_cast<void>(Redo()); }, "", prism::Icon::Redo);
            redoItem.enabled = !redo.empty();
            return std::vector<prism::MenuItem>{std::move(undoItem), std::move(redoItem)};
        }});
        desc.menus.push_back({"Help", [] {
            return std::vector<prism::MenuItem>{
                prism::MenuItem::Item("Drag from a pin to add a node, or right-click the canvas", {}).disabled(),
                prism::MenuItem::Item("Tap a node to edit it in Details; its values are also in the node", {}).disabled(),
                prism::MenuItem::Item("Name a constant to make it a parameter a material can change", {}).disabled()};
        }});
        return BuildEditorHeader(std::move(desc));
    }

    prism::Ref<prism::Widget> BuildToolbar() {
        auto row = prism::hbox(3.0F);
        row->setPadding(prism::Margin(5.0F, 1.0F, 5.0F, 1.0F));
        auto save = ToolButton(prism::Icon::Save, "Save the material graph", "Save");
        save->onClick = [this] { static_cast<void>(Save()); };
        row->add(save, CentreSlot());
        row->add(HSeparator(), CentreSlot());
        auto undoButton = ToolButton(prism::Icon::Undo, "Undo");
        undoButton->onClick = [this] { static_cast<void>(Undo()); };
        auto redoButton = ToolButton(prism::Icon::Redo, "Redo");
        redoButton->onClick = [this] { static_cast<void>(Redo()); };
        row->add(undoButton, CentreSlot());
        row->add(redoButton, CentreSlot());
        row->add(HSeparator(), CentreSlot());
        auto add = ToolButton(prism::Icon::Layers, "Add a node", "Add Node");
        add->onClick = [this] {
            if (canvas) {
                const prism::Rect r = canvas->rect();
                canvas->openPalette(prism::Vec2{r.x + 24.0F, r.y + 24.0F});
            }
        };
        auto layout = ToolButton(prism::Icon::Grid, "Lay the nodes out left to right", "Auto Layout");
        layout->onClick = [this] {
            if (canvas) {
                canvas->autoLayout(false);
            }
        };
        auto fit = ToolButton(prism::Icon::Frame, "Show the whole graph", "Fit");
        fit->onClick = [this] {
            if (canvas) {
                canvas->frameAll();
            }
        };
        row->add(add, CentreSlot());
        row->add(layout, CentreSlot());
        row->add(fit, CentreSlot());
        auto bar = prism::make<prism::Border>();
        bar->setBackground(prism::ThemeColor(&prism::Theme::header));
        bar->setChild(row);
        return bar;
    }

    // ---- every frame
    void Refresh() {
        if (canvasDirty) {
            RebuildCanvas();
        }
        if (compileDirty) {
            Compile();
        }
        if (detailsDirty) {
            detailsDirty = false;
            RebuildDetails();
        }
        if (tab) {
            tab->setDirty(Dirty());
        }
        if (statusLabel) {
            statusLabel->setText(status);
        }
    }
};

// -------------------------------------------------------------------------------------- the window

struct EditorMaterialGraphEditor::PendingOpen final {
    std::filesystem::path path;
    std::mutex mutex;
    Asset::MaterialGraphAsset graph;
    bool succeeded = false;
    bool cancelled = false;
    std::string error;
    std::atomic_bool finished{false};
};

EditorMaterialGraphEditor::EditorMaterialGraphEditor(Editor& editor, EditorHost& host) : m_editor(editor), m_host(host) {}

EditorMaterialGraphEditor::~EditorMaterialGraphEditor() {
    if (m_loadSession != 0U) {
        m_editor.GetLoadingManager().CancelSession(m_loadSession);
        m_loadSession = 0U;
    }
    m_pendingOpen.reset();
    if (m_window != 0 && m_host.IsReady()) {
        m_host.CloseWindow(m_window);
    }
}

bool EditorMaterialGraphEditor::IsOpen() const noexcept {
    return m_impl != nullptr;
}

bool EditorMaterialGraphEditor::IsDirty() const {
    return m_impl != nullptr && m_impl->Dirty();
}

bool EditorMaterialGraphEditor::SaveScreenshot(const std::filesystem::path& path) {
    return m_window != 0 && m_host.SaveWindowScreenshot(m_window, path);
}

void EditorMaterialGraphEditor::Frame() {
    if (!m_host.IsReady()) {
        return;
    }
    // Publish a completed background read on the editor thread. The currently open document
    // remains intact until the replacement has loaded and its window has been created successfully.
    if (m_pendingOpen && m_pendingOpen->finished.load(std::memory_order_acquire)) {
        const std::shared_ptr<PendingOpen> completed = m_pendingOpen;
        Asset::MaterialGraphAsset loaded;
        bool succeeded = false;
        bool cancelled = false;
        std::string error;
        {
            std::lock_guard lock(completed->mutex);
            loaded = std::move(completed->graph);
            succeeded = completed->succeeded;
            cancelled = completed->cancelled;
            error = completed->error;
        }
        m_pendingOpen.reset();
        m_loadSession = 0U;

        if (succeeded) {
            if (m_impl != nullptr && m_impl->Dirty()) {
                m_editor.m_contentStatusMessage =
                    "The Material Graph finished loading, but the current document has unsaved changes. Save or close it before switching.";
            } else {
                auto nextImpl = std::make_unique<Impl>(m_editor, m_host, *this);
                nextImpl->path = completed->path;
                nextImpl->graph = loaded;
                nextImpl->saved = std::move(loaded);
                const int nextWindow = m_host.OpenWindow(
                    nextImpl->Build(),
                    "Material Graph - " + completed->path.filename().string(),
                    kWindowWidth,
                    kWindowHeight);
                if (nextWindow == 0) {
                    m_editor.m_contentStatusMessage =
                        "Could not open a window for " + completed->path.filename().string() + ".";
                } else {
                    if (m_window != 0) {
                        m_host.CloseWindow(m_window);
                    }
                    m_impl = std::move(nextImpl);
                    m_window = nextWindow;
                    m_host.FocusWindow(m_window);
                }
            }
        } else if (!cancelled) {
            m_editor.m_contentStatusMessage = error.empty()
                ? "Could not read " + completed->path.filename().string() + " as a material graph."
                : "Could not read " + completed->path.filename().string() + ": " + error;
        }
    }

    if (m_editor.m_materialGraphOpenRequest.has_value()) {
        const std::filesystem::path wanted = *m_editor.m_materialGraphOpenRequest;
        m_editor.m_materialGraphOpenRequest.reset();
        if (m_impl != nullptr && m_impl->path == wanted) {
            if (m_loadSession != 0U) {
                m_editor.GetLoadingManager().CancelSession(m_loadSession);
                m_loadSession = 0U;
                m_pendingOpen.reset();
            }
            m_host.FocusWindow(m_window);
        } else if (m_impl != nullptr && m_impl->Dirty()) {
            m_editor.m_contentStatusMessage = "Save or close " + m_impl->path.filename().string() + " first.";
        } else if (m_pendingOpen && m_pendingOpen->path == wanted) {
            // The same document is already being read; do not enqueue duplicate work.
        } else {
            if (m_loadSession != 0U) {
                m_editor.GetLoadingManager().CancelSession(m_loadSession);
                m_loadSession = 0U;
            }
            m_pendingOpen.reset();

            auto pending = std::make_shared<PendingOpen>();
            pending->path = wanted;
            const EditorLoadSessionId session = m_editor.GetLoadingManager().CreateSession();
            if (session == 0U) {
                pending->error = "The editor loading service is shutting down.";
                pending->finished.store(true, std::memory_order_release);
            } else {
                const std::weak_ptr<PendingOpen> weakPending = pending;
                const EditorLoadRequestId request = m_editor.GetLoadingManager().Submit(
                    session,
                    100,
                    [pending, wanted](
                        const EditorLoadCancellation& cancellation,
                        const EditorLoadProgressReporter& progress) {
                        if (cancellation.IsCancellationRequested()) {
                            return;
                        }
                        progress.Report(EditorLoadStage::Reading, 0.05F, "Reading material graph");
                        Asset::MaterialGraphAsset loaded;
                        const bool loadedOk = Asset::LoadMaterialGraphAsset(wanted, loaded);
                        if (cancellation.IsCancellationRequested()) {
                            return;
                        }
                        {
                            std::lock_guard lock(pending->mutex);
                            pending->succeeded = loadedOk;
                            if (loadedOk) {
                                pending->graph = std::move(loaded);
                            } else {
                                pending->error = "The file is missing, invalid, or unsupported.";
                            }
                        }
                        progress.Report(
                            EditorLoadStage::Processing,
                            0.9F,
                            loadedOk ? "Preparing material graph document" : "Material graph read failed");
                    },
                    [weakPending](const EditorLoadResult& result) {
                        if (const std::shared_ptr<PendingOpen> state = weakPending.lock()) {
                            {
                                std::lock_guard lock(state->mutex);
                                state->cancelled = result.cancelled;
                                if (!result.succeeded && !result.cancelled && state->error.empty()) {
                                    state->error = result.error;
                                }
                            }
                            state->finished.store(true, std::memory_order_release);
                        }
                    });
                if (request == 0U) {
                    pending->error = "The editor loading service rejected the request.";
                    pending->finished.store(true, std::memory_order_release);
                } else {
                    m_loadSession = session;
                }
            }
            m_pendingOpen = std::move(pending);
        }
    }
    if (m_impl == nullptr || m_window == 0) {
        return;
    }
    if (m_host.WindowCloseRequested(m_window)) {
        m_host.ClearCloseRequest(m_window);
        m_impl->RequestClose();
    }
    if (m_impl->closeNow) {
        if (m_loadSession != 0U) {
            m_editor.GetLoadingManager().CancelSession(m_loadSession);
            m_loadSession = 0U;
        }
        m_pendingOpen.reset();
        m_host.CloseWindow(m_window);
        m_window = 0;
        m_impl.reset();
        return;
    }
    m_host.App().runInWindow(m_window, [this] { m_impl->Refresh(); });
    if (m_impl->previewView) {
        // The backdrop follows the setting (and the theme) at once, with no new render: the picture is see-through.
        const EditorExtendedPreferences& preferences = m_editor.m_extendedPreferences;
        const prism::Color window = prism::theme().window;
        const std::array<float, 3> shown = ResolvePreviewBackground(
            preferences.previewBackgroundMode,
            {preferences.previewBackgroundColor.r, preferences.previewBackgroundColor.g, preferences.previewBackgroundColor.b},
            {static_cast<float>(window.r) / 255.0F, static_cast<float>(window.g) / 255.0F, static_cast<float>(window.b) / 255.0F});
        const auto channel = [](const float v) { return static_cast<std::uint8_t>(std::clamp(v, 0.0F, 1.0F) * 255.0F + 0.5F); };
        prism::Color backdrop;   // the author's choice of a preview backdrop, not a theme colour
        backdrop.r = channel(shown[0]);
        backdrop.g = channel(shown[1]);
        backdrop.b = channel(shown[2]);
        m_impl->previewView->setBackdrop(backdrop);
    }
    if (m_impl->previewView && m_impl->previewView->visible()) {
        const prism::Rect rect = m_impl->previewView->rect();
        if (rect.w >= 8.0F && rect.h >= 8.0F) {
            Impl& impl = *m_impl;
            const float scale = PixelsPerUnit(m_host.CaptureViewInput(m_window, rect).dpiScale);
            const int width = std::max(8, static_cast<int>(std::floor(rect.w * scale)));
            const int height = std::max(8, static_cast<int>(std::floor(rect.h * scale)));
            const std::size_t codeHash = std::hash<std::string>{}(impl.compiled.ok ? impl.compiled.snippet : std::string()) ^
                                         (static_cast<std::size_t>(impl.graph.settings.blend) << 3U) ^ (impl.graph.settings.unlit ? 0x55U : 0U) ^
                                         std::hash<float>{}(impl.graph.settings.alphaCutoff);
            const float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - impl.previewClock).count();
            const bool clockMoved = impl.UsesTime() && seconds - impl.previewTimeDrawn >= 1.0F / 30.0F;
            if (codeHash != impl.previewCodeHash || width != impl.previewWidth || height != impl.previewHeight || clockMoved || impl.previewShapeChanged) {
                MaterialThumbnailRenderer& renderer = m_editor.m_materialThumbnailRenderer;
                renderer.SetGraphTime(seconds);
                {
                    std::vector<MaterialThumbnailGraphValue> values;
                    for (const Asset::MaterialGraphParameter& parameter : impl.compiled.parameters) {
                        values.push_back(MaterialThumbnailGraphValue{parameter.uniform, parameter.type == Asset::MaterialPinType::Float, parameter.defaultValue});
                    }
                    renderer.SetGraphParameters(values);
                }
                renderer.SetPreviewShape(impl.previewShape);
                renderer.SetPreviewCamera(impl.previewYaw, impl.previewPitch, impl.previewZoom);
                impl.previewShapeChanged = false;
                impl.previewTimeDrawn = seconds;
                impl.previewOk = impl.compiled.ok && renderer.SetGraphSnippet(impl.compiled.snippet,
                    impl.graph.settings.blend == Asset::MaterialGraphBlend::Masked ? std::max(0.001F, impl.graph.settings.alphaCutoff) : 0.0F,
                    impl.graph.settings.unlit);
                Asset::MaterialAsset surface;   // the graph decides the surface; the rest is the plain defaults
                // A Texture Sample reads the material's albedo map: a checker stands in so the node shows something.
                MaterialThumbnailTextures maps;
                maps.albedo.width = 64;
                maps.albedo.height = 64;
                maps.albedo.srgb = true;
                maps.albedo.rgba8.resize(64U * 64U * 4U);
                for (int y = 0; y < 64; ++y) {
                    for (int x = 0; x < 64; ++x) {
                        const bool light = (((x / 8) + (y / 8)) & 1) == 0;
                        const std::uint8_t value = light ? 235U : 90U;
                        std::uint8_t* px = &maps.albedo.rgba8[(static_cast<std::size_t>(y) * 64U + static_cast<std::size_t>(x)) * 4U];
                        px[0] = value;
                        px[1] = value;
                        px[2] = value;
                        px[3] = 255U;
                    }
                }
                std::uintptr_t texture = renderer.RenderThumbnail(surface, maps, width, height);
                // Back to the plain material so an Asset Table thumbnail never shows this graph.
                static_cast<void>(renderer.SetGraphSnippet(std::string()));
                if (texture != 0U) {
                    int w = 0;
                    int h = 0;
                    std::vector<std::uint32_t> pixels;
                    if (ReadTexturePixels(texture, true, w, h, pixels)) {
                        impl.previewView->setPixels(std::move(pixels), w, h);
                    }
                    EditorUiAssets::DeleteDynamicTexture(texture);
                    impl.previewWidth = width;
                    impl.previewHeight = height;
                    impl.previewCodeHash = codeHash;
                }
            }
        }
    }
    m_host.RenderWindow(m_window, {});
}

} // namespace AE::Editor
